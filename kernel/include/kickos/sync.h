// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Kernel synchronization primitives: priority-inheritance mutexes, plain words, and the
// wait-queue park and resume calls.

#ifndef KICKOS_SYNC_H
#define KICKOS_SYNC_H

#include <kickos/word_record.h>
#include <kickos/thread.h>

#include <kickos/sys/errno.h>
#include <kickos/held.h>
#include <kickos/time.h>

struct arch_aspace;

namespace kickos
{
    class IrqLock;

    // Delivered as wait_result to a lock() caller woken by an owner that exited holding the
    // mutex: the lock is held, but the protected invariant may be inconsistent. Negative and
    // still an acquire, unlike every other negative return.
    static constexpr intptr_t MUTEX_OWNER_DIED = -KOS_EOWNERDEAD;

    // Remove and return the highest-priority waiter (FIFO among equals), or nullptr. Under the
    // caller's IrqLock, which an ISR already holds. Pure select+unlink, with no state or
    // schedule change. The priority scan is lazy at-pop, so a waiter boosted while parked needs no
    // re-queue.
    Thread* wq_pop_highest(List& q);
    // The same choice without unlinking. Under the same IrqLock a following wq_pop_highest
    // returns this exact thread.
    Thread* wq_peek_highest(List& q);
    // What every park asks for, minted only by park_cancel_pending.
    class ParkToken
    {
    public:
        [[gnu::hot]]
        [[nodiscard]] bool cancelled() const
        {
            return c_->cancel_kind != CANCEL_NONE and not c_->dying;
        }

    private:
        explicit ParkToken(Thread const* c) : c_(c)
        {
        }

        friend ParkToken park_cancel_pending(Thread const* c);

        Thread const* c_;
    };

    // Ask under IrqLock before any side effect in a blocking operation, and heed cancelled():
    // a cancel raised after syscall entry checked it but before the thread is BLOCKED leaves
    // no waiter to wake. Do not move the ask into the park itself: a transaction may already be
    // committed. The answer stays valid until the lock releases.
    [[nodiscard]] inline ParkToken park_cancel_pending(Thread const* c)
    {
        return ParkToken(c);
    }

    using WqBlock = uint32_t(List& q, WaitKind kind, void* obj, Thread* woken, Held held);
    using WqPark = uint32_t(List& q, WaitKind kind, void* obj, Held held);
    using ParkQueueless = uint32_t(Thread* c, WaitKind kind, void* obj, Held held);

    // wq_block(ask)(q, kind, obj, woken, held): park current on q and switch away. Thread context
    // only. Hold one continuous IrqLock across the block decision and this call to avoid lost
    // wakes. kind and obj identify the queue for cancellation and timeout cleanup.
    // wq_pop_highest clears them; re-parking must set them again. Pass any thread readied by
    // wake_no_resched as woken so the park's reschedule places it if this core does not select
    // it. Returns the epoch for wq_confirm_resume.
    inline WqBlock& wq_block(ParkToken const&)
    {
        // Declared only here and at its definition, so no park reaches it without a token.
        WqBlock wq_block;
        return wq_block;
    }

    // wq_park(ask)(q, kind, obj, held): wq_block without the switch, for a caller that lends its
    // priority once it is on `q`, where the lend's recomputes count it, and then reschedules.
    inline WqPark& wq_park(ParkToken const&)
    {
        // As wq_block's.
        WqPark wq_park;
        return wq_park;
    }

    // park_queueless(ask)(c, kind, obj, held): park `current` on no list at all. The wait edge
    // is then the only thing that can find it again, so `kind` must be a kind some waker sweeps
    // for (thread.h). Detaches from the ready set without rescheduling, so the caller decides
    // when to switch away and may link the thread somewhere else first. The waker writes
    // wait_result and clears the edge before waking; a parked thread never writes its own
    // result. Returns the epoch for wq_confirm_resume, sampled before anything the caller does
    // next can switch.
    inline ParkQueueless& park_queueless(ParkToken const&)
    {
        // As wq_block's.
        ParkQueueless park_queueless;
        return park_queueless;
    }

    // The threads on ended task `t`'s run list take again what every waiter on a watch of its
    // death lends them. Caller holds IrqLock.
    void watch_lend_task(Task* t, Held held);
    // The threads of every task task_watch_lend_owe marked take again what the watches on its
    // death lend them. Caller holds IrqLock.
    void watch_lend_settle(Held held);
    // `o` raised to `p`, or its effective priority recomputed, and the change passed on along
    // what it waits on: a mutex's holder, the server of its call, and the threads of an ended task
    // a watch it waits on names. A raise for a waiter is made once the waiter is on the queue it
    // waits on, or the recomputes do not count it. Any thread of the chain may be the current one,
    // so a span that neither parks nor wakes ends with sched::resched_after_lend. Caller holds
    // IrqLock.
    void pi_raise(Thread* o, uint8_t p, Held held);
    void pi_settle(Thread* o, Held held);

    // Wake every thread parked on the console, then reschedule for the highest of them and `top`, one
    // the caller readied itself.
    void console_wake(Held held, Thread* top = nullptr);

    // A publish's drain: returns once every kernel chip writer counted before its handover began
    // has left, parked until the last one's leave wakes it. A cancel does not end it: those
    // writers never block, so the wait is theirs alone. Caller holds no lock.
    void console_publish_drain(void);

    // The console refused the calling writer's line of `needed` ring bytes. Where another context
    // is mid-line outside the ring the writer parks until that line ends. Otherwise, on a backend
    // with no TX interrupt the writer drains the ring itself until the line fits, and on one whose
    // TX interrupt drains it the writer parks until that drain frees the room
    // (console_tx_room_freed), a publish or a reclaim. 0 to offer the line again, -KOS_ECANCELED where the caller is
    // cancelled, before or during it, and -KOS_ETIMEDOUT once `stall_ns` passed with no byte
    // leaving the ring; KOS_LIMIT_NONE waits with no bound. Caller holds no lock.
    int console_room_wait(uint32_t needed, uint64_t stall_ns);
    // What holds `t` off a console written outside the ring, 0 for nothing: KOS_LIMIT_NONE where the
    // line is given on as it ends, else the nanoseconds to wait before offering again. `*queue` is
    // where a user writer waits, null for a record's. Caller holds IrqLock.
    uint64_t console_line_wait(Thread const* t, List** queue, Held held);
    // Wake `next`, the writer the console's line is promised to, where it waits on `waiters`, and with
    // `others` every thread parked on the console, then reschedule for the highest of them. Caller holds
    // IrqLock.
    void console_line_give(Thread* next, List& waiters, bool others, Held held);

    // After blocking, release IrqLock and call wq_confirm_resume before reading
    // waker-written state such as wait_result:
    //   { IrqLock lock; epoch = wq_block(ask)(q, kind, obj, nullptr); }
    //   wq_confirm_resume(c, epoch);
    //   result = c->wait_result;
    // ARM may execute instructions after unmasking before PendSV runs. The barrier
    // prevents reading pre-block state. It is a no-op on synchronous-switch backends.
    void wq_confirm_resume(Thread* c, uint32_t epoch);

    // The priority-inheritance mutex on a user word (kickos/sys/abi.h, kos_mutex_t), entered
    // only on contention, thread context only. Both take their own IrqLock and must not be
    // called under one: a retry drops it, and mutex_lock runs the resume barrier and the
    // wait_result read outside it (see wq_confirm_resume).
    //
    // No limit waits forever, and a passed deadline is a try. Returns 0 when locked;
    // -KOS_EOWNERDEAD when locked from a dead holder, where the lock is held and this is not a
    // failed acquire; -KOS_EBUSY at once for KOS_POLL when held elsewhere, and -KOS_ETIMEDOUT
    // past any other deadline, a try lending no priority; -KOS_ECANCELED when cancelled waiting;
    // -KOS_EDEADLK for a word the caller holds or a wait that would close a cycle no wait of
    // which has a limit, refused without parking or a boost; -KOS_EINVAL or -KOS_EFAULT for a
    // word the caller may not name (word_ref); -KOS_EINVAL for a word that disagrees with the
    // record of its waiters, or whose record is a plain word's; -KOS_EFAULT for a wait whose word
    // left the caller's reach.
    int mutex_lock(uintptr_t va, uint64_t limit, uint32_t kind = KOS_LIMIT_MONOTONIC);
    // Hands the word to the highest waiter, then recomputes the ex-holder's effective priority
    // over what it still holds. Returns 0, -KOS_EPERM if the caller is not the holder,
    // -KOS_EINVAL for a plain word's record, or word_ref's refusal. `dead` gives back what a dead
    // holder left unrepaired: the highest waiter, or with none the next taker, is told of the
    // death as this caller was.
    int mutex_unlock(uintptr_t va, bool dead = false);
    // `dying` is past Thread::dying and its unmaps: hand every record it holds to its top
    // waiter with MUTEX_OWNER_DIED, then recompute the dying thread's priority over what it
    // still holds. A word it holds with no waiter keeps its id, which the next taker finds dead.
    void mutex_owner_exit(Thread* dying, Held held);
    // Whose threads lose a write: where a backend translates, those of a space.
#if KICKOS_HAVE_ASPACE
    using WordReachOwner = struct arch_aspace*;
#else
    using WordReachOwner = Task const*;
#endif
    // `owner` no longer reaches [base, base + bytes) as ordinary writable memory: every waiter of
    // it parked through an address in there ends with -KOS_EFAULT. Caller holds IrqLock.
    void word_reach_lost(WordReachOwner owner, uintptr_t base, size_t bytes, Held held);
    // The plain word pair (<kickos/sys.h>, kos_word_wait and kos_word_wake), thread
    // context only, each taking its own IrqLock: word_wake drops it to retry a lost
    // compare-and-swap. A PI record's word answers -KOS_EINVAL to both, as a plain record's does
    // to mutex_lock and mutex_unlock.
    //
    // word_wait parks the caller on the word's plain record while the word holds `expected`,
    // asking for a pending cancel first. 1 woken with a unit, 0 woken without one, or the ABI's
    // refusals.
    int word_wait(uintptr_t va, uint32_t expected, uint64_t limit,
                  uint32_t kind = KOS_LIMIT_MONOTONIC);
    // Wakes min(n, parked) waiters, the highest first and FIFO among equals, handing a unit to the
    // first min(units, woken); the units left are added to the count only where no waiter
    // remains. Answers how many it woke, or the ABI's refusals with nothing done.
    int word_wake(uintptr_t va, uint32_t n, uint32_t units);

    // A waiter leaves the record it parked on: its last waiter frees it. Caller holds IrqLock.
    void word_waiter_left(WordRecord* m);

    // Puts `caller`, parked in CALL_REPLY_WAIT, on the list of those `server` owes a reply, where
    // it lends its priority, and takes it off: O(1) both. The wait edge moves with the list: a
    // thread is on it exactly while its wait_server() is `server`. Caller holds IrqLock.
    void reply_donor_park(Thread* server, Thread* caller);
    void reply_donor_unpark(Thread* caller);

    // The only writers of Endpoint::server on a live endpoint, keeping that field and the
    // server's served-endpoint chain in step; endpoint_create seats both itself. set()
    // re-seats: it unlinks `ep` from a previous server first, so recv may call it on every
    // arrival. Caller holds IrqLock.
    void endpoint_server_set(Endpoint* ep, Thread* t);
    void endpoint_server_clear(Endpoint* ep);

    // A pool slot reset to a fresh endpoint charged to `charged`'s ENDPOINTS budget, its index,
    // or with *out unchanged -1 when the pool is full and SLOT_OVER_BUDGET when the budget
    // refuses. Caller holds IrqLock.
    [[nodiscard]] int endpoint_slot_claim(Task const* charged, Endpoint** out);

    // The single effective-priority recompute funnel. t's effective prio is the max of its
    // base_prio, the highest waiter across every mutex it holds, the prio of every caller
    // parked on t->reply_waiters, the highest parked SEND_WAIT caller on each endpoint
    // where ep->server == t, every thread parked on the death of a task whose run list t is
    // on, and, once that task has ended, every thread parked on a notification bit a watch on its
    // death raises. Never a restore-to-base: a mutex unlock mid-transaction must not
    // deflate a live call donation. Every term is O(donors) and none is bounded by a configured
    // pool capacity: the callers a server keeps unanswered are one. It runs interrupt-masked on
    // every mutex unlock, reply and close.
    // Caller holds IrqLock.
    uint8_t thread_effective_prio(Thread* t);
}

// The console's driver-death reclaim (kickos/console_tx.h notes the death). Puts the UART back in
// a known polled state so panic and ordinary kprintf still reach the wire, and writes the records
// held for the dead driver. Idempotent, and a no-op if the console was never
// published, if no death is noted, while a publish is handing over (its set_user acts on the
// note), or while ANY live thread still holds arch_console_reclaim_window(). Only a thread
// DEATH can free that window, so a refusal is retried at the next death.
void console_on_driver_death(void);

#endif
