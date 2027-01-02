// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The notification object: a word of pending bits, the threads parked on it, each with the mask
// it accepts, and the chain of signallers that raise into it. A raised bit is handed to the
// highest-priority waiter that accepts it, the first parked among equals, and to no other; one
// nobody accepts stays pending. So no pending bit is ever one a parked thread accepts. A CAP_NOTIFY
// carries a badge, which is the bit a signal through that capability sets; an IRQ binding
// attached with a KOS_WATCH_IRQ watch is one signaller among others, and a CAP_SIGNAL holder
// calling kos_notify is another. An object with no line attached is a complete notification.
//
// Rights: CAP_WAIT to wait; CAP_SIGNAL to signal and to be installed as a signaller; both to
// attach a line. Claiming a line still needs AUTH_IRQ.

#ifndef KICKOS_NOTIFY_H
#define KICKOS_NOTIFY_H

#include <stddef.h>
#include <stdint.h>

#include <kickos/config.h>
#include <kickos/held.h>
#include <kickos/time.h>

namespace kickos
{
    struct Thread;   // kickos/thread.h
    struct CapEntry; // kickos/cap.h

    // Every "none" sentinel below is zero. `struct Kernel` is one statically-allocated object,
    // and a single non-zero default member initialiser anywhere inside it moves the whole
    // object out of .bss and into .data, where its initialiser image costs flash. So each of
    // them stores a biased value, as kcap_free_ref does: zero is the sentinel and every real
    // value is one more than itself.

    // "No signaller on this chain". The chain threads IrqBinding::next_signaller, whose
    // entries are binding pool indices biased by one, not handles: the chain is walked only
    // under IrqLock in thread context, where a freed slot has already been unlinked.
    static constexpr uint8_t NOTIFY_SIGNALLER_NONE = 0;

    inline uint8_t notify_signaller_ref(int index)
    {
        return static_cast<uint8_t>(index + 1);
    }
    inline int notify_signaller_index(uint8_t ref)
    {
        return static_cast<int>(ref) - 1;
    }

    // A task's watch stores a notification's generational handle biased by one.
    // The unbiased zero would be slot 0 at generation 0, the first handle the pool ever hands out.
    // Only the all-ones handle biases to zero, and SlotPool's reserved index keeps it unmintable.
    inline int32_t notify_ref_store(int handle)
    {
        return static_cast<int32_t>(static_cast<uint32_t>(handle) + 1u);
    }
    inline int notify_ref_handle(int32_t stored)
    {
        return static_cast<int>(static_cast<uint32_t>(stored) - 1u);
    }

    // A freed slot keeps its last contents (slotpool.h), so notify_create seats every field but
    // hold_mark; none of them is a live default.
    struct Notification
    {
        // The parked waiters, linked through Thread::notify_next, the last parked first.
        Thread* waiters = nullptr;
        // Raised bits nothing has consumed, none of them accepted by a waiter.
        uint32_t pending = 0;
        // Head of the signaller chain, a biased binding pool index, or NOTIFY_SIGNALLER_NONE.
        uint8_t signallers = NOTIFY_SIGNALLER_NONE;
        // Non-zero once an ended task may have a watch on its death raising here, so a wait
        // parking or woken finds what it lends to; cleared by a look that finds none.
        uint8_t lend_mark = 0;
        // The capabilities that carry CAP_WAIT; the last to go ends every wait.
        uint8_t wait_holders = 0;
        // The holdings epoch that last counted this slot (cap.cc).
        uint16_t hold_mark = 0;
#if KICKOS_AMP_NODE
        // The bits the NODE watches on each node raise here.
        uint32_t node_bits[KICKOS_AMP_NODES] = {};
#endif
    };
#if KICKOS_AMP_NODE
    static_assert(offsetof(Notification, node_bits) == sizeof(void*) + 12,
                  "the small fields fill two words");
#else
    static_assert(sizeof(Notification) == 2 * sizeof(void*) + 8,
                  "16 bytes at 32 bits, 24 at 64");
#endif

    // Create a notification and install a full-rights CAP_NOTIFY naming it. 0 with the cap in
    // *out_cap, or -KOS_E*: ENOMEM (pool), EMFILE (cap table), EOVERFLOW (task budget).
    int notify_create(Thread* c, uint32_t* out_cap);

    // Mint a second name for the object `src_cap` already names, badged with `bit` and
    // carrying the source's rights. The badge is set at the copy and never afterwards: an
    // unbadged capability is the unconfined one, a badged copy reaches only its own bit, and
    // `src_cap` itself must be unbadged or a holder could re-reach the whole object. 0 with
    // the new capability in *out_cap, or -KOS_E*: EBADF, EINVAL (bit at or above
    // KCAP_BADGE_BITS), EACCES (a badged source cannot mint), EMFILE (the caller's
    // cap table), EOVERFLOW (the object's reference count is at its ceiling).
    int notify_badge(Thread* c, uint32_t src_cap, uint32_t bit, uint32_t* out_cap);

    // Raise this capability's badge bit. Requires CAP_SIGNAL. 0, also where the bit was already
    // set, or -KOS_EBADF / -KOS_EACCES. An unbadged capability raises bit 0.
    int notify_signal(Thread* c, uint32_t cap_handle);

    // The notification `cap_handle` names, for a wait. Requires CAP_WAIT. Null with *err a
    // KOS_E*: EBADF, EACCES, or above one kernel core EPERM, `c`'s own mask not being exactly its
    // lines' claim core. Caller holds IrqLock.
    Notification* notify_named(Thread* c, uint32_t cap_handle, int* err);

    // Wait for any bit of `mask` on the notification `cap_handle` names, until the monotonic
    // `deadline`. On entry every chained signaller whose badge is in `mask` and which owes a rearm
    // is rearmed, so a driver that never acks cannot deadlock its line. The answer is the bits
    // handed to this thread and those of `mask` pending when it runs, in the high half
    // (notify_wait_bits), their signallers owing a rearm at the next wait. Else -KOS_E*: EINVAL (an
    // empty mask, which could only ever block forever), what notify_named refuses, EAGAIN
    // (KOS_POLL with no bit of `mask` pending), ETIMEDOUT, ECANCELED, or EBADF where the last
    // capability to wait went under the wait.
    int64_t notify_wait(Thread* c, uint32_t cap_handle, uint32_t mask, uint64_t deadline);
    // The answer of a wait that took `bits`: 0 in the low half, the bits in the high one.
    constexpr int64_t notify_wait_bits(uint32_t bits)
    {
        return static_cast<int64_t>(static_cast<uint64_t>(bits) << 32);
    }

    // `t`, listed, left its park by a wake other than a raise: off the waiters, handed nothing.
    // Settles what it lent through a watch. Caller holds IrqLock.
    void notify_waiter_left(Thread* t, Held held);

    // `c` ends: the bits it was handed and never answered go to the next waiter or back to
    // pending. Can switch. Runs in exit_current's first locked block, once a death that ends the
    // task has ended every member's wait, and before the capability sweep. Caller holds IrqLock.
    void notify_thread_ended(Thread* c, Held held);

    // A capability that carried CAP_WAIT went, or lost that right. The last one ends every wait on
    // the object with -KOS_EBADF, the highest thread readied kept in *top (sched::keep_top), and lets
    // its lines go (irq_signallers_release). Caller holds IrqLock.
    void notify_wait_dropped(int obj_handle, Thread** top, Held held);

    // Drop one reference to notification `obj_handle`; free the slot at refs -> 0, O(the thread
    // pool) then. Caller holds IrqLock.
    void notify_ref_drop(int obj_handle);

    // Raise `bit`, one bit, in `n`: handed to its waiter, which is woken, or left pending. False
    // where it was pending already. ISR-safe: it resolves nothing and allocates nothing. O(the
    // waiters of `n`), and where `n` is marked (notify_lend_mark), the cost of notify_lend_owe and
    // of the lends it moves too. Takes IrqLock; the signal syscalls nest it.
    bool notify_raise(Notification* n, uint32_t bit);

    // The same raise from a path that may not reschedule yet: the waiter is woken without a
    // switch, and returned for the caller's deferred wake to take. Null where there is none.
    Thread* notify_raise_deferred(Notification* n, uint32_t bit);

    // The bit INDEX a CAP_NOTIFY capability raises: its badge's, or 0 unbadged.
    uint32_t notify_cap_bit(CapEntry const& e);

    // A parked receiver's wait_result where a bit it accepts ended the park; never returned to user.
    constexpr int32_t RECV_NOTIFIED = INT32_MIN + 3;

    // The fused receive's window. open() names the notification and rearms the signallers `mask`
    // covers: true where a bit of it is pending, and nothing parks. again() asks before a
    // second park: 0 to park, RECV_NOTIFIED with a bit pending, or -KOS_EBADF where nobody can wait
    // on the notification any more. park() lists `c`, parked on its endpoint
    // in the caller's span. bits() is what the wait may report: `handed`, the notify_bits of a
    // park that ended, with the pending bits of `mask`. leave() closes the window and consumes
    // `bits`; where the caller could not report them (`told` false), `handed` goes to the next waiter
    // or back to pending and the rest stays. Caller holds IrqLock.
    bool notify_window_open(Thread* c, Notification* n, uint32_t mask, Held held);
    int notify_window_again(Thread const* c, uint32_t mask);
    void notify_window_park(Thread* c, uint32_t mask, Held held);
    uint32_t notify_window_bits(Thread const* c, uint32_t handed, uint32_t mask);
    void notify_window_leave(Thread* c, uint32_t handed, uint32_t bits, bool told, Held held);

    // An ended task's watch on its death raises into `n`. Null-safe. Caller holds IrqLock.
    void notify_lend_mark(Notification* n);
    // The highest priority of the threads parked for a bit of `mask`, else 0. Caller holds IrqLock.
    uint8_t notify_lender_prio(Notification const* n, uint32_t mask);
    // `w`'s priority moved: where it is parked on a notification, every task a watch on whose
    // death raises there is owed a recompute (task_watch_lend_owe), and the mark goes where there
    // is none. Whether one was owed. O(the task pool + the declarations + the INSTANCE watches
    // armed on the dying ones) where the object is marked, else O(1). Caller holds IrqLock.
    bool notify_lend_owe(Thread* w);

#if KICKOS_AMP_NODE
    // Raise the bits of every NODE watch on a node of the set `nodes`. O(the notification pool) for
    // each of them. Caller holds IrqLock, in an interrupt.
    void notify_nodes_stopped(uint32_t nodes, Held held);
#endif
}

#endif
