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

        [[gnu::hot]]
        Notification* bound_object_of(Thread* c)
        {
            if (c == nullptr or c->notify_bound == KOS_NOTIFY_UNBOUND)
            {
                return nullptr;
            }
            return kernel().notifies.resolve(notify_bound_handle(c->notify_bound));
        }

        // Consume the pending bits within `mask` and answer them. Their lines are flagged for
        // rearm here and never in the ISR: that is what makes ack;compute;wait phantom-free.
        uint32_t take_pending(Notification* n, uint32_t mask)
        {
            uint32_t const taken = n->pending & mask;
            n->pending = n->pending & ~taken;
            irq_signallers_owe_rearm(n, taken);
            return taken;
        }

        // The wait's answer: `n`'s bits within `mask` go to `c`'s word at `out`, then leave
        // pending. Caller holds IrqLock, so no raise lands between the write and the take.
        int deliver_pending(Thread* c, Notification* n, uint32_t mask, uintptr_t out)
        {
            uint32_t const bits = n->pending & mask;
            if (not kaccess_to_user(user_space_of(c), out, &bits, sizeof(bits)))
            {
                return -KOS_EFAULT;
            }
            (void)take_pending(n, bits);
            return 0;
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
        n->bound = nullptr;
        n->accept = 0;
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

    namespace
    {
        // Latch `bit` and detach the waiter it wakes, answering that waiter, or nullptr when
        // the bit stays pending. The caller wakes the waiter itself.
        [[gnu::hot]]
        Thread* raise_take(Notification* n, uint32_t bit, bool* changed)
        {
            *changed = (n->pending & bit) == 0u;
            n->pending = n->pending | bit;
            Thread* const t = n->bound;
            if (t == nullptr)
            {
                return nullptr; // latched for whatever server binds next
            }
            if ((n->accept & bit) == 0u)
            {
                return nullptr; // no wait open on this bit: it stays pending
            }
            if (t->wait_notify() == n)
            {
                // Normal delivery preserves wait_result; only an early wake changes it.
                t->clear_wait_edge();
                return t;
            }
            // Wake an accepting fused receive with -KOS_ENOTIFY; its opts carry the taken bits.
            if (t->state == ThreadState::BLOCKED and t->wait_kind == WAIT_EP_RECV)
            {
                t->wait_queue->unlink(&t->link);
                t->clear_wait_edge();
                t->wait_result = -KOS_ENOTIFY;
                return t;
            }
            return nullptr;
        }
    }

    [[gnu::hot]]
    bool notify_raise(Notification* n, uint32_t bit)
    {
        IrqLock lock;
        bool changed = false;
        Thread* const t = raise_take(n, bit, &changed);
        if (t != nullptr)
        {
            sched::wake(t, lock);
        }
        return changed;
    }

    Thread* notify_raise_deferred(Notification* n, uint32_t bit)
    {
        IrqLock lock;
        bool changed = false;
        Thread* const t = raise_take(n, bit, &changed);
        if (t != nullptr and sched::wake_no_resched(t, lock))
        {
            return t;
        }
        return nullptr;
    }

#if KICKOS_AMP_NODE
    void notify_nodes_stopped(uint32_t nodes, Held)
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
            for (uint32_t node = 0; node < KICKOS_AMP_NODES; node++)
            {
                if ((nodes & (1u << node)) != 0u)
                {
                    mask = mask | n->node_bits[node];
                }
            }
            if (mask != 0u)
            {
                (void)notify_raise(n, mask);
            }
        }
    }
#endif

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
        if (not notify_raise(n, bit))
        {
            return -KOS_EALREADY;
        }
        return 0;
    }

    int notify_bind(Thread* c, uint32_t cap_handle)
    {
        IrqLock lock;
        int err = 0;
        Notification* const n = notify_of_cap(c, cap_handle, CAP_WAIT, &err);
        if (n == nullptr)
        {
            return -err;
        }
        int const obj = static_cast<int>(cap_lookup(c, cap_handle)->obj);
        if (n->bound == c)
        {
            return 0; // idempotent, and it must not take a second reference
        }
        if (n->bound != nullptr)
        {
            return -KOS_EBUSY; // one bound waiter per object
        }
        if (c->notify_bound != KOS_NOTIFY_UNBOUND)
        {
            return -KOS_EBUSY; // one object per thread: the TCB names exactly one
        }
        // The bind takes a reference of its own: leaning on the binder's capability would
        // hand a stranger this object the moment that capability closed.
        if (not obj_ref_inc(CapType::CAP_NOTIFY, obj, 0))
        {
            return -KOS_EOVERFLOW;
        }
        n->bound = c;
        n->accept = 0;
        c->notify_bound = notify_bound_store(obj);
        return 0;
    }

    namespace
    {
        // Clear the binding `c` holds on `n` and drop the reference it took. The caller has
        // established that n->bound == c.
        void unbind_locked(Thread* c, Notification* n, int obj)
        {
            n->bound = nullptr;
            n->accept = 0;
            c->notify_bound = KOS_NOTIFY_UNBOUND;
            // pending is left: it is the next server's, exactly as it was the last one's.
            notify_ref_drop(obj);
        }
    }

    int notify_unbind(Thread* c)
    {
        IrqLock lock;
        if (c->notify_bound == KOS_NOTIFY_UNBOUND)
        {
            return -KOS_EPERM;
        }
        notify_unbind_self(c, lock);
        return 0;
    }

    void notify_unbind_self(Thread* c, Held)
    {
        if (c == nullptr or c->notify_bound == KOS_NOTIFY_UNBOUND)
        {
            return;
        }
        int const obj = notify_bound_handle(c->notify_bound);
        Notification* const n = kernel().notifies.resolve(obj);
        if (n == nullptr)
        {
            // Unreachable under correct refcounting: the bind's own reference keeps the slot
            // live. Clear the name anyway rather than leave a handle nothing backs.
            c->notify_bound = KOS_NOTIFY_UNBOUND;
            return;
        }
        KICKOS_DEBUG_ASSERT(n->bound == c);
        unbind_locked(c, n, obj);
    }

    void notify_ref_drop(int obj_handle)
    {
        Kernel& k = kernel();
        int const idx = obj_ref_last(k.notifies, k.notifies.refs(), obj_handle);
        if (idx < 0)
        {
            return;
        }
        // A waiter parked here is the bound thread, and its bind holds a reference of its own,
        // so this count cannot reach zero under it. The same fact is what lets the last IRQ
        // capability close while a driver is parked: the driver is parked on the object, not on
        // the line.
        Notification const* const n = k.notifies.slot(idx);
        KICKOS_ASSERT(n->bound == nullptr);
        KICKOS_ASSERT(n->signallers == NOTIFY_SIGNALLER_NONE);
        task_watch_notify_gone(obj_handle);
        k.notifies.free(obj_handle);
    }

    [[gnu::hot]]
    uint32_t notify_pending_of(Thread* c)
    {
        Notification const* const n = bound_object_of(c);
        if (n == nullptr)
        {
            return 0;
        }
        return n->pending;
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
        Thread const* const w = n->bound;
        if (w == nullptr or (n->accept & mask) == 0 or w->state != ThreadState::BLOCKED)
        {
            return 0;
        }
        if (w->wait_notify() != n and w->wait_kind != WAIT_EP_RECV)
        {
            return 0;
        }
        return w->prio;
    }

    namespace
    {
        // notify_lend_owe over `n`, the object `w` is bound to.
        __attribute__((always_inline)) inline bool lend_owe(Notification* n, Thread const* w)
        {
            if (n->lend_mark == 0)
            {
                return false;
            }
            int const obj = notify_bound_handle(w->notify_bound);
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
    }

    bool notify_lend_owe(Thread* w)
    {
        Notification* const n = bound_object_of(w);
        if (n == nullptr)
        {
            return false;
        }
        return lend_owe(n, w);
    }

#if KICKOS_KERNEL_CORES > 1
    int notify_wait_admit(Thread* c)
    {
        Notification const* const n = bound_object_of(c);
        if (n == nullptr)
        {
            return 0;
        }
        return irq_admit_signallers(c, n);
    }
#endif

    [[gnu::hot]]
    uint32_t notify_wait_enter(Thread* c, uint32_t mask, Held held)
    {
        Notification* const n = bound_object_of(c);
        if (n == nullptr or mask == 0)
        {
            return 0;
        }
        // Rearm before the window opens, exactly as the standalone wait does: a line whose
        // event the previous pass consumed is still masked until here.
        irq_signallers_rearm(n, mask, held);
        n->accept = mask;
        return mask;
    }

    [[gnu::hot]]
    bool notify_lend_woken(Thread* t)
    {
        Notification* const n = bound_object_of(t);
        if (n == nullptr or n->accept == 0 or n->lend_mark == 0)
        {
            return false;
        }
        return lend_owe(n, t);
    }

    void notify_lend_window(Thread* c, Held held)
    {
        if (notify_lend_woken(c))
        {
            watch_lend_settle(held);
        }
    }

    [[gnu::hot]]
    int notify_wait_leave(Thread* c, uint32_t opened, uintptr_t out, Held)
    {
        Notification* const n = bound_object_of(c);
        if (n == nullptr)
        {
            return 0;
        }
        n->accept = 0;
        return deliver_pending(c, n, opened, out);
    }

    [[gnu::hot]]
    int64_t notify_wait(Thread* c, uint32_t mask, uint64_t deadline)
    {
        WaitLimit const limit(deadline);
        if (mask == 0)
        {
            return -KOS_EINVAL; // a wait nothing can ever satisfy
        }
        Notification* n = nullptr;
        uint32_t epoch = 0;
        {
            IrqLock lock;
            n = bound_object_of(c);
#if KICKOS_KERNEL_CORES > 1
            if (n != nullptr)
            {
                int const arc = irq_admit_signallers(c, n);
                if (arc != 0)
                {
                    return arc;
                }
            }
#endif
            // Cancellation takes precedence over a missing binding.
            ParkToken const ask = park_cancel_pending(c);
            if (ask.cancelled())
            {
                return -KOS_ECANCELED;
            }
            if (n == nullptr)
            {
                return -KOS_EPERM; // the bind is the authority to receive
            }
            irq_signallers_rearm(n, mask, lock);
            if ((n->pending & mask) != 0)
            {
                return notify_wait_bits(take_pending(n, mask));
            }
            if (limit.poll())
            {
                return -KOS_EAGAIN;
            }
            if (ktime_limit_passed(limit))
            {
                return -KOS_ETIMEDOUT;
            }
            n->accept = mask;
            // `n` survives the park: this thread's own bind holds a reference on the object,
            // so nothing another thread can close frees it under a parked waiter.
            c->wait_result = 0; // normal delivery leaves this result unchanged
            epoch = park_queueless(ask)(c, WAIT_NOTIFY, n, lock);
            ktime_limit_arm(c, limit, lock);
            if (lend_owe(n, c))
            {
                watch_lend_settle(lock);
            }
            sched::reschedule(nullptr, lock);
        }
        // Mandatory, and outside the lock: where the switch is only pended when the block
        // scope's lock drops, a wait_result read before this returns the pre-block value.
        wq_confirm_resume(c, epoch);
        {
            IrqLock lock;
            n->accept = 0;
            if (c->wait_result != 0)
            {
                // Left as the rearm above set it: the line is masked at its next interrupt, which
                // finds nobody waiting.
                return static_cast<int>(c->wait_result);
            }
            return notify_wait_bits(take_pending(n, mask));
        }
    }
}
