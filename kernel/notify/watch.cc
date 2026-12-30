// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/watch.h>

#include <kickos/ampwindow.h>
#include <kickos/cap.h>
#include <kickos/endpoint.h>
#include <kickos/irq.h>
#include <kickos/irqlock.h>
#include <kickos/notify.h>
#include <kickos/start_watch.h>
#include <kickos/task.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

namespace kickos
{
    namespace
    {
        // Indexed by enum kos_watch_kind: the event bits each kind defines, 0 for no kind.
        constexpr uint16_t WATCH_EVENTS[] = {
            0u,
            KOS_TASK_READY | KOS_TASK_DEAD | KOS_TASK_ENDED,
            KOS_IRQ_FIRED,
            KOS_INSTANCE_STARTABLE,
            KOS_NODE_STOPPED,
        };
        constexpr uint32_t WATCH_KIND_COUNT = sizeof(WATCH_EVENTS) / sizeof(WATCH_EVENTS[0]);
        static_assert(KOS_WATCH_TASK == 1 and KOS_WATCH_IRQ == 2 and KOS_WATCH_INSTANCE == 3
                          and KOS_WATCH_NODE == 4 and WATCH_KIND_COUNT == 5,
                      "WATCH_EVENTS is indexed by enum kos_watch_kind");
        constexpr uint32_t WATCH_FLAGS_MASK = 0xFFu;

        struct Target
        {
            Notification* n;
            int obj;
            uint8_t bit;
        };

        // The notification a watch raises, `need` being CAP_SIGNAL and more where the source costs
        // its waiter more than a bit; the capability's badge is the bit.
        int target_of(Thread* c, uint32_t notify_cap, uint8_t need, Target* out)
        {
            int err = 0;
            Notification* const n = static_cast<Notification*>(
                cap_resolve_e(c, notify_cap, CapType::CAP_NOTIFY, need, &err));
            if (n == nullptr)
            {
                return -err;
            }
            CapEntry const* const e = cap_lookup(c, notify_cap);
            out->n = n;
            out->obj = static_cast<int>(e->obj);
            out->bit = static_cast<uint8_t>(notify_cap_bit(*e));
            return 0;
        }

        int watch_task(Thread* c, uint32_t events, uint32_t source, uint32_t notify_cap, Held held)
        {
            int err = 0;
            Task* const t = task_resolve_created(c, static_cast<kos_task_t>(source), &err);
            if (t == nullptr)
            {
                return -err;
            }
            if (events == 0)
            {
                task_watch_disarm(t, held);
                return 0;
            }
            if ((events & KOS_TASK_READY) != 0 and not task_watch_ready_named(t))
            {
                return -KOS_EINVAL;
            }
            // Resolved before the old watch goes, so a refused re-arm keeps it.
            Target to{};
            int const rc = target_of(c, notify_cap, CAP_SIGNAL, &to);
            if (rc != 0)
            {
                return rc;
            }
            task_watch_arm(t, to.obj, to.bit, events, held);
            return 0;
        }

        int watch_irq(Thread* c, uint32_t events, uint32_t source, uint32_t notify_cap)
        {
            int err = 0;
            IrqBinding* const b = irq_watch_source(c, source, &err);
            if (b == nullptr)
            {
                return -err;
            }
            if (events == 0)
            {
                return -KOS_ENOTSUP;
            }
            if (irq_watch_bound(b))
            {
                return -KOS_EBUSY;
            }
            // CAP_WAIT too: the line's core binds the object's waiter, and its rate is not the
            // waiter's to refuse.
            Target to{};
            int const rc = target_of(c, notify_cap, CAP_SIGNAL | CAP_WAIT, &to);
            if (rc != 0)
            {
                return rc;
            }
            return irq_watch_arm(b, to.n, to.obj, to.bit);
        }

        int watch_instance(Thread* c, uint32_t decl, uint32_t notify_cap, uint32_t* out_cap,
                           Held held)
        {
            int const rc = instance_watch_admit(c, decl);
            if (rc != 0)
            {
                return rc;
            }
#if KICKOS_KERNEL_CORES > 1
            // As the create's admission: a grace period that has elapsed is reclaimed first.
            irq_retire_drain();
#endif
            if (task_decl_clear(decl, c))
            {
                return -KOS_EALREADY;
            }
            Target to{};
            int const trc = target_of(c, notify_cap, CAP_SIGNAL, &to);
            if (trc != 0)
            {
                return trc;
            }
            return start_watch_arm(c, decl, to.obj, to.bit, out_cap, held);
        }

        int watch_node(Thread* c, uint32_t events, uint32_t node, uint32_t notify_cap)
        {
#if KICKOS_AMP_NODE
            if (node >= amp::NODE_MAX)
            {
                return -KOS_ENOENT;
            }
            if (node == amp::self())
            {
                return -KOS_EINVAL;
            }
            if (KICKOS_AMP_SHARED_IMAGE)
            {
                return -KOS_ENOTSUP;
            }
            Target to{};
            int const rc = target_of(c, notify_cap, CAP_SIGNAL, &to);
            if (rc != 0)
            {
                return rc;
            }
            // The capability's own bit alone: another holder's watch on the object stands.
            uint32_t const mask = 1u << to.bit;
            uint32_t& armed = to.n->node_bits[node];
            if (events == 0)
            {
                armed = armed & ~mask;
                return 0;
            }
            if (endpoint_far_node_stopped(node))
            {
                (void)notify_raise(to.n, mask);
                return 0;
            }
            armed = armed | mask;
            return 0;
#else
            (void)c;
            (void)events;
            (void)node;
            (void)notify_cap;
            return -KOS_ENOENT;
#endif
        }
    }

    int watch_call(Thread* c, uint32_t spec, uintptr_t source, uint32_t notify_cap,
                   uint32_t* out_cap)
    {
        uint32_t const kind = spec >> KOS_WATCH_KIND_SHIFT;
        uint32_t const flags = (spec >> KOS_WATCH_FLAGS_SHIFT) & WATCH_FLAGS_MASK;
        uint32_t const events = spec & KOS_WATCH_EVENTS_MASK;
        if (kind >= WATCH_KIND_COUNT)
        {
            return -KOS_EINVAL;
        }
        uint32_t const known = WATCH_EVENTS[kind];
        if (known == 0 or flags != 0 or (events & ~known) != 0)
        {
            return -KOS_EINVAL;
        }
        if (events == 0 and kind == KOS_WATCH_TASK and notify_cap != KOS_CAP_NONE)
        {
            return -KOS_EINVAL;
        }
        if (events == 0 and kind == KOS_WATCH_INSTANCE)
        {
            return -KOS_EINVAL;
        }
        uint32_t const handle = static_cast<uint32_t>(source);
        if (static_cast<uintptr_t>(handle) != source)
        {
            return -KOS_EBADF;
        }
        IrqLock lock;
        switch (static_cast<kos_watch_kind>(kind))
        {
            case KOS_WATCH_TASK:
            {
                return watch_task(c, events, handle, notify_cap, lock);
            }
            case KOS_WATCH_IRQ:
            {
                return watch_irq(c, events, handle, notify_cap);
            }
            case KOS_WATCH_INSTANCE:
            {
                return watch_instance(c, handle, notify_cap, out_cap, lock);
            }
            case KOS_WATCH_NODE:
            {
                return watch_node(c, events, handle, notify_cap);
            }
        }
        return -KOS_EINVAL;
    }
}
