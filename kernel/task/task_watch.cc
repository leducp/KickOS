// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/task_watch.h>

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/kernel.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

namespace kickos
{
    namespace
    {
        // A link names an entry by its task's pool slot plus one in the high byte and its index
        // in the low one. LINK_NONE ends a list and is an empty head.
        using Link = uint16_t;
        constexpr Link LINK_NONE = 0;
        constexpr uint32_t LINK_INDEX_MASK = 0xFFu;
        static_assert(KICKOS_TASK_SLOT_CEILING < 0xFF and KCAP_WIDTH_CEILING <= 0xFF,
                      "a link packs a task slot plus one and a capability index in a byte each");
        static_assert(sizeof(CapEntry::obj_gen) == 2 * sizeof(Link),
                      "an entry's obj_gen holds its two links");

        // A CAP_WATCH's badge: the bit it raises, and above it the events it asks for.
        constexpr uint32_t BADGE_BIT_MASK = 0x1Fu;
        constexpr unsigned BADGE_EVENTS_SHIFT = 8;

        int slot_of(Task const* t)
        {
            return static_cast<int>(t - kernel().tasks().begin());
        }

        Task* holder_of(Link link)
        {
            return &kernel().tasks()[static_cast<int>(link >> 8) - 1];
        }

        // An entry's address holds from its install to its close: a table is detached only once
        // its task's sweep has emptied it. `link` names one.
        CapEntry* entry_of(Link link)
        {
            return cap_slot(holder_of(link)->caps.chunks, link & LINK_INDEX_MASK);
        }

        Link next_of(CapEntry const& e)
        {
            return static_cast<Link>(e.obj_gen & 0xFFFFu);
        }

        Link prev_of(CapEntry const& e)
        {
            return static_cast<Link>(e.obj_gen >> 16);
        }

        void seat(CapEntry* e, Link prev, Link next)
        {
            e->obj_gen = (static_cast<uint32_t>(prev) << 16) | next;
        }

        // Never null while the entry stands: its reference pins the object.
        Notification* target_of(CapEntry const& e)
        {
            return kernel().notifies.resolve(e.obj);
        }

        uint32_t mask_of(CapEntry const& e)
        {
            return 1u << (cap_badge(e) & BADGE_BIT_MASK);
        }

        bool asks(CapEntry const& e, uint32_t events)
        {
            return ((cap_badge(e) >> BADGE_EVENTS_SHIFT) & events) != 0;
        }

        // The first watch of a task's death from link `x` on, `x` moved past it, or null.
        CapEntry* next_of_death(Link* x)
        {
            while (*x != LINK_NONE)
            {
                CapEntry* const e = entry_of(*x);
                *x = next_of(*e);
                if (asks(*e, KOS_TASK_DEAD))
                {
                    return e;
                }
            }
            return nullptr;
        }
    }

    int task_watch_arm(Thread* c, Task* t, int notify_obj, uint32_t bit, uint32_t events,
                       uint32_t* out_cap, Held held)
    {
        if (not obj_ref_inc(CapType::CAP_WATCH, notify_obj, 0))
        {
            return -KOS_EOVERFLOW;
        }
        int const rc = cap_install(c, notify_obj, CapType::CAP_WATCH, 0, out_cap);
        if (rc != 0)
        {
            obj_ref_undo(CapType::CAP_WATCH, notify_obj, 0);
            return rc;
        }
        uint32_t const index = *out_cap & KCAP_INDEX_MASK;
        CapEntry* const e = cap_slot(c->task->caps.chunks, index);
        cap_badge_seat(e, (events << BADGE_EVENTS_SHIFT) | bit);
        e->watched = static_cast<uint8_t>(slot_of(t));
        Link const self =
            static_cast<Link>((static_cast<uint32_t>(slot_of(c->task) + 1) << 8) | index);
        seat(e, LINK_NONE, t->watches);
        if (t->watches != LINK_NONE)
        {
            CapEntry* const first = entry_of(t->watches);
            seat(first, self, next_of(*first));
        }
        t->watches = self;
        if (task_ending(t) and asks(*e, KOS_TASK_DEAD))
        {
            notify_lend_mark(target_of(*e));
            watch_lend_task(t, held);
        }
        Thread* top = nullptr;
        if (asks(*e, t->marks))
        {
            top = notify_raise_deferred(target_of(*e), mask_of(*e));
        }
        sched::resched_after_lend(top, held);
        return 0;
    }

    void task_watch_close(CapEntry& e, Held held)
    {
        Task* const t = &kernel().tasks()[e.watched];
        Link const prev = prev_of(e);
        Link const next = next_of(e);
        if (prev == LINK_NONE)
        {
            t->watches = next;
        }
        else
        {
            CapEntry* const before = entry_of(prev);
            seat(before, prev_of(*before), next);
        }
        if (next != LINK_NONE)
        {
            CapEntry* const after = entry_of(next);
            seat(after, prev, next_of(*after));
        }
        if (task_ending(t) and asks(e, KOS_TASK_DEAD))
        {
            watch_lend_task(t, held);
        }
    }

    void task_watch_close_all(Task* t, Held held)
    {
        while (t->watches != LINK_NONE)
        {
            cap_watch_drop(holder_of(t->watches), t->watches & LINK_INDEX_MASK, held);
        }
    }

    Thread* task_watch_raise(Task const* t, uint32_t events, Held held)
    {
        Thread* top = nullptr;
        for (Link x = t->watches; x != LINK_NONE;)
        {
            CapEntry const* const e = entry_of(x);
            x = next_of(*e);
            if (not asks(*e, events))
            {
                continue;
            }
            Thread* const woken = notify_raise_deferred(target_of(*e), mask_of(*e));
            if (woken != nullptr)
            {
                sched::keep_top(woken, &top, held);
            }
        }
        return top;
    }

    bool task_watch_mark(Task const* t)
    {
        bool any = false;
        Link x = t->watches;
        for (CapEntry* e = next_of_death(&x); e != nullptr; e = next_of_death(&x))
        {
            notify_lend_mark(target_of(*e));
            any = true;
        }
        return any;
    }

    uint8_t task_watch_lend(Task const* t)
    {
        uint8_t p = 0;
        if (not task_ending(t))
        {
            return p;
        }
        Link x = t->watches;
        for (CapEntry* e = next_of_death(&x); e != nullptr; e = next_of_death(&x))
        {
            uint8_t const w = notify_lender_prio(target_of(*e), mask_of(*e));
            if (w > p)
            {
                p = w;
            }
        }
        return p;
    }

    bool task_watch_owe_into(int notify_obj)
    {
        bool any = false;
        for (Task& t : kernel().tasks())
        {
            if (not task_ending(&t))
            {
                continue;
            }
            Link x = t.watches;
            for (CapEntry* e = next_of_death(&x); e != nullptr; e = next_of_death(&x))
            {
                if (e->obj == notify_obj)
                {
                    task_watch_lend_owe(&t);
                    any = true;
                    break;
                }
            }
        }
        return any;
    }
}
