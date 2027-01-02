// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/notify.h>

#include <kickos/aspace.h>
#include <kickos/cap.h>
#include <kickos/debug.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/start_watch.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/time.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

namespace kickos
{
    uint32_t notify_cap_bit(CapEntry const& e)
    {
        uint32_t const stored = cap_badge(e);
        if (stored == KCAP_BADGE_NONE)
        {
            return 0;
        }
        return stored - 1u;
    }

    namespace
    {
        Notification* notify_of_cap(Thread* c, uint32_t cap_handle, uint8_t need, int* err)
        {
            return static_cast<Notification*>(
                cap_resolve_e(c, cap_handle, CapType::CAP_NOTIFY, need, err));
        }

        // An ended task may be lent to through `n`, whose waiters just changed.
        __attribute__((noinline)) bool lend_owe_marked(Notification* n)
        {
            Kernel& k = kernel();
            int const obj = k.notifies.handle_for(k.notifies.index_of(n));
            bool owed = task_watch_owe_into(obj);
            if (start_watch_owe_into(obj))
            {
                owed = true;
            }
            if (not owed)
            {
                n->lend_mark = 0;
            }
            return owed;
        }

        __attribute__((always_inline)) inline bool lend_owe(Notification* n)
        {
            return n->lend_mark != 0 and lend_owe_marked(n);
        }

        // `c`, parked in the caller's span, waits on `n` for a bit of `mask`.
        [[gnu::hot]]
        void waiter_list(Thread* c, Notification* n, uint32_t mask, Held held)
        {
            c->notify_bits = mask;
            c->notify_listed = 1;
            c->notify_next = n->waiters;
            n->waiters = c;
            if (lend_owe(n))
            {
                watch_lend_settle(held);
            }
        }

        // The highest-priority waiter for a bit of `bits`, taken off its park with every one of
        // them it accepts in its notify_bits, or null. The caller wakes it.
        [[gnu::hot]]
        Thread* waiter_take(Notification* n, uint32_t bits, Held held)
        {
            Thread* t = nullptr;
            Thread** link = nullptr;
            // Pushed at the head, so the last of equals here is the one that parked first.
            for (Thread** at = &n->waiters; *at != nullptr; at = &(*at)->notify_next)
            {
                Thread* const w = *at;
                if ((w->notify_bits & bits) != 0u and (t == nullptr or w->prio >= t->prio))
                {
                    t = w;
                    link = at;
                }
            }
            if (t == nullptr)
            {
                return nullptr;
            }
            *link = t->notify_next;
            t->notify_listed = 0;
            t->notify_bits = t->notify_bits & bits;
            // Normal delivery to kos_notify_wait keeps the 0 its park seated.
            if (t->wait_kind == WAIT_EP_RECV)
            {
                t->wait_queue->unlink(&t->link);
                t->wait_result = RECV_NOTIFIED;
            }
            t->clear_wait_edge();
            if (lend_owe(n))
            {
                watch_lend_settle(held);
            }
            return t;
        }

        // `bit` to its waiter, or latched. False where it was pending already.
        __attribute__((always_inline)) inline bool raise_one(Notification* n, uint32_t bit,
                                                              Held held)
        {
            Thread* const t = waiter_take(n, bit, held);
            if (t == nullptr)
            {
                bool const changed = (n->pending & bit) == 0u;
                n->pending = n->pending | bit;
                return changed;
            }
            sched::wake(t, held);
            return true;
        }

        // Each of `bits` to its waiter, the rest latched, then one pass for the threads readied.
        // The lines of bits given back by a thread that never answered them are still marked fired.
        void raise_set(Notification* n, uint32_t bits, Held held)
        {
            Thread* top = nullptr;
            // Nobody waits for a bit that is pending.
            uint32_t left = bits & ~n->pending;
            while (left != 0u)
            {
                Thread* const t = waiter_take(n, left, held);
                if (t == nullptr)
                {
                    break;
                }
                left = left & ~t->notify_bits;
                if (sched::wake_no_resched(t, held))
                {
                    sched::keep_top(t, &top, held);
                }
            }
            n->pending = n->pending | left;
            if (top != nullptr)
            {
                sched::resched_after_wake(top, held);
            }
        }
    }

    int notify_create(Thread* c, uint32_t* out_cap)
    {
        IrqLock lock;
        *out_cap = KCAP_INVALID;
        Kernel& k = kernel();
        int const i = k.notifies.alloc(c->task);
        Notification* const n = k.notifies.at(i); // total over alloc()'s refusals, below
        if (i == SLOT_OVER_BUDGET)
        {
            return -KOS_EAGAIN; // the task holds its budget of notifications
        }
        if (n == nullptr)
        {
            return -KOS_ENOMEM;
        }
        // A freed slot keeps its last occupant's fields, so each is seated here.
        n->pending = 0;
        n->waiters = nullptr;
        n->wait_holders = 1;
        n->signallers = NOTIFY_SIGNALLER_NONE;
        n->lend_mark = 0;
#if KICKOS_AMP_NODE
        for (uint32_t& bits : n->node_bits)
        {
            bits = 0;
        }
#endif
        k.notifies.refs()[i] = 1; // the creator's cap is the first reference
        int const obj = k.notifies.handle_for(i);
        uint32_t cap = KCAP_INVALID;
        int const rc = cap_install(c, obj, CapType::CAP_NOTIFY,
                                   CAP_WAIT | CAP_SIGNAL | CAP_TRANSFER, &cap);
        if (rc != 0)
        {
            k.notifies.refs()[i] = 0;
            k.notifies.free(obj);
            return rc;
        }
        *out_cap = cap;
        return 0;
    }

    int notify_badge(Thread* c, uint32_t src_cap, uint32_t bit, uint32_t* out_cap)
    {
        IrqLock lock;
        *out_cap = KCAP_INVALID;
        if (bit >= KCAP_BADGE_BITS)
        {
            return -KOS_EINVAL;
        }
        CapEntry const* const e = cap_lookup(c, src_cap);
        if (e == nullptr or e->type != static_cast<uint8_t>(CapType::CAP_NOTIFY)
            or not cap_obj_live(*e))
        {
            return -KOS_EBADF;
        }
        // Refused, not re-seated: a holder able to mint from a badged capability reaches
        // every bit of the object and the confinement a badge exists for is vacuous.
        if (cap_badge(*e) != KCAP_BADGE_NONE)
        {
            return -KOS_EACCES;
        }
        int const obj = e->obj;
        uint8_t const rights = e->rights;
        return cap_install_copy(c, obj, CapType::CAP_NOTIFY, rights, bit + 1u, out_cap);
    }

    [[gnu::hot]]
    bool notify_raise(Notification* n, uint32_t bit)
    {
        IrqLock lock;
        return raise_one(n, bit, lock);
    }

    Thread* notify_raise_deferred(Notification* n, uint32_t bit)
    {
        IrqLock lock;
        Thread* const t = waiter_take(n, bit, lock);
        if (t == nullptr)
        {
            n->pending = n->pending | bit;
            return nullptr;
        }
        if (sched::wake_no_resched(t, lock))
        {
            return t;
        }
        return nullptr;
    }

#if KICKOS_AMP_NODE
    void notify_nodes_stopped(uint32_t nodes, Held held)
    {
        Kernel& k = kernel();
        for (int i = 0; i < k.notifies.count(); i++)
        {
            // A freed slot keeps its last occupant's watches.
            if (k.notifies.refs()[i] == 0)
            {
                continue;
            }
            Notification* const n = k.notifies.slot(i);
            uint32_t mask = 0;
            for (uint32_t left = nodes; left != 0u; left = left & (left - 1u))
            {
                mask = mask | n->node_bits[__builtin_ctz(left)];
            }
            if (mask != 0u)
            {
                raise_set(n, mask, held);
            }
        }
    }
#endif

    [[gnu::hot]]
    int notify_signal(Thread* c, uint32_t cap_handle)
    {
        IrqLock lock;
        int err = 0;
        Notification* const n = notify_of_cap(c, cap_handle, CAP_SIGNAL, &err);
        if (n == nullptr)
        {
            return -err;
        }
        // cap_lookup cannot fail here: the resolve above went through it.
        CapEntry const* const e = cap_lookup(c, cap_handle);
        uint32_t const bit = 1u << notify_cap_bit(*e);
        // No controller access here: a signal must never unmask an unserviced line, and a
        // waiter must be idempotent about finding no work.
        (void)raise_one(n, bit, lock);
        return 0;
    }

    [[gnu::hot]]
    Notification* notify_named(Thread* c, uint32_t cap_handle, int* err)
    {
        KICKOS_ASSERT_EXCLUSION_HELD();
        *err = KOS_EBADF;
        CapEntry const* const e = cap_lookup(c, cap_handle);
        if (e == nullptr or e->type != static_cast<uint8_t>(CapType::CAP_NOTIFY))
        {
            return nullptr;
        }
        if ((e->rights & CAP_WAIT) == 0)
        {
            *err = KOS_EACCES;
            return nullptr;
        }
        Notification* const n = kernel().notifies.resolve_at(e->obj, e->obj_gen);
#if KICKOS_KERNEL_CORES > 1
        if (n != nullptr)
        {
            int const rc = irq_admit_signallers(c, n);
            if (rc != 0)
            {
                *err = -rc;
                return nullptr;
            }
        }
#endif
        return n;
    }

    void notify_waiter_left(Thread* t, Held held)
    {
        Notification* const n = t->notify_on;
        Thread** at = &n->waiters;
        while (*at != t)
        {
            at = &(*at)->notify_next;
        }
        *at = t->notify_next;
        t->notify_listed = 0;
        t->notify_bits = 0;
        if (lend_owe(n))
        {
            watch_lend_settle(held);
        }
    }

    void notify_thread_ended(Thread* c, Held held)
    {
        Notification* const n = c->notify_on;
        if (n == nullptr)
        {
            return;
        }
        c->notify_on = nullptr;
        raise_set(n, c->notify_bits, held);
    }

    void notify_wait_dropped(int obj_handle, Thread** top, Held held)
    {
        Notification* const n = kernel().notifies.resolve(obj_handle);
        if (n == nullptr)
        {
            return;
        }
        n->wait_holders--;
        if (n->wait_holders != 0)
        {
            return;
        }
        while (n->waiters != nullptr)
        {
            Thread* const w = n->waiters;
            if (thread_abort_park_no_resched(w, -KOS_EBADF, held))
            {
                sched::keep_top(w, top, held);
            }
        }
        irq_signallers_release(n, held);
    }

    void notify_ref_drop(int obj_handle)
    {
        Kernel& k = kernel();
        int const idx = obj_ref_last(k.notifies, k.notifies.refs(), obj_handle);
        if (idx < 0)
        {
            return;
        }
        Notification const* const n = k.notifies.slot(idx);
        KICKOS_ASSERT(n->waiters == nullptr); // notify_wait_dropped ended their waits
        KICKOS_ASSERT(n->signallers == NOTIFY_SIGNALLER_NONE);
        // A thread woken and not run since still names it.
        for (int i = 0; i < k.threads.next; i++)
        {
            Thread& t = k.threads.slots()[i];
            if (t.notify_on == n)
            {
                t.notify_on = nullptr;
            }
        }
        task_watch_notify_gone(obj_handle);
        k.notifies.free(obj_handle);
    }

    void notify_lend_mark(Notification* n)
    {
        if (n != nullptr)
        {
            n->lend_mark = 1;
        }
    }

    uint8_t notify_lender_prio(Notification const* n, uint32_t mask)
    {
        uint8_t p = 0;
        for (Thread const* w = n->waiters; w != nullptr; w = w->notify_next)
        {
            if ((w->notify_bits & mask) != 0u and w->prio > p)
            {
                p = w->prio;
            }
        }
        return p;
    }

    bool notify_lend_owe(Thread* w)
    {
        if (w->notify_listed == 0)
        {
            return false;
        }
        return lend_owe(w->notify_on);
    }

    [[gnu::hot]]
    bool notify_window_open(Thread* c, Notification* n, uint32_t mask, Held held)
    {
        c->notify_on = n;
        c->notify_bits = 0; // what notify_thread_ended gives back until a park is handed some
        irq_signallers_rearm(n, mask, held);
        return (n->pending & mask) != 0u;
    }

    int notify_window_again(Thread const* c, uint32_t mask)
    {
        Notification const* const n = c->notify_on;
        if (n == nullptr or n->wait_holders == 0)
        {
            return -KOS_EBADF;
        }
        if ((n->pending & mask) != 0u)
        {
            return RECV_NOTIFIED;
        }
        return 0;
    }

    [[gnu::hot]]
    void notify_window_park(Thread* c, uint32_t mask, Held held)
    {
        waiter_list(c, c->notify_on, mask, held);
    }

    [[gnu::hot]]
    uint32_t notify_window_bits(Thread const* c, uint32_t handed, uint32_t mask)
    {
        // Null where the notification was freed since the wake.
        Notification const* const n = c->notify_on;
        if (n == nullptr)
        {
            return handed;
        }
        return handed | (n->pending & mask);
    }

    [[gnu::hot]]
    void notify_window_leave(Thread* c, uint32_t handed, uint32_t bits, bool told, Held held)
    {
        Notification* const n = c->notify_on;
        c->notify_on = nullptr;
        if (n == nullptr)
        {
            return;
        }
        if (not told)
        {
            raise_set(n, handed, held);
            return;
        }
        n->pending = n->pending & ~bits;
        irq_signallers_owe_rearm(n, bits);
    }

    [[gnu::hot]]
    int64_t notify_wait(Thread* c, uint32_t cap_handle, uint32_t mask, uint64_t deadline)
    {
        WaitLimit const limit(deadline);
        if (mask == 0)
        {
            return -KOS_EINVAL; // a wait nothing can ever satisfy
        }
        uint32_t epoch = 0;
        {
            IrqLock lock;
            ParkToken const ask = park_cancel_pending(c);
            if (ask.cancelled())
            {
                return -KOS_ECANCELED;
            }
            int err = 0;
            Notification* const n = notify_named(c, cap_handle, &err);
            if (n == nullptr)
            {
                return -err;
            }
            // Before the pending test: a line whose event a wait took is masked until here.
            irq_signallers_rearm(n, mask, lock);
            uint32_t const ready = n->pending & mask;
            if (ready != 0u)
            {
                n->pending = n->pending & ~ready;
                irq_signallers_owe_rearm(n, ready);
                return notify_wait_bits(ready);
            }
            if (limit.poll())
            {
                return -KOS_EAGAIN;
            }
            if (ktime_limit_passed(limit))
            {
                return -KOS_ETIMEDOUT;
            }
            c->notify_on = n;
            c->wait_result = 0; // normal delivery leaves this result unchanged
            epoch = park_queueless(ask)(c, WAIT_NOTIFY, n, lock);
            ktime_limit_arm(c, limit, lock);
            waiter_list(c, n, mask, lock);
            sched::reschedule(nullptr, lock);
        }
        // Mandatory, and outside the lock: where the switch is only pended when the block
        // scope's lock drops, a wait_result read before this returns the pre-block value.
        wq_confirm_resume(c, epoch);
        {
            IrqLock lock;
            // Null where the notification was freed since the wake.
            Notification* const n = c->notify_on;
            uint32_t bits = c->notify_bits;
            c->notify_on = nullptr;
            if (c->wait_result != 0)
            {
                return static_cast<int>(c->wait_result);
            }
            if (n != nullptr)
            {
                bits = bits | (n->pending & mask);
                n->pending = n->pending & ~bits;
                irq_signallers_owe_rearm(n, bits);
            }
            return notify_wait_bits(bits);
        }
    }
}
