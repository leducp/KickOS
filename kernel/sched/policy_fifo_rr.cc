// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The FIFO + round-robin scheduling policy. This TU owns the ready structure (per-priority
// intrusive FIFO lists plus a priority bitmap) and the RR slice, reached only through the
// policy_* functions sched.h declares. A thread is sliced where it is RR with a quantum.

#include <kickos/sched.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/time.h>
#include <kickos/config.h>
#include <kickos/debug.h>

namespace kickos
{
    namespace
    {
        int top_prio(uint32_t bm)
        {
            if (bm == 0)
            {
                return -1;
            }
            return 31 - __builtin_clz(bm);
        }

        // Above one core, `prio` is a field a peer may write under the lock while the thread
        // is linked here, so the key used must be the one this core seated.
        inline uint32_t rq_key(Thread const* t)
        {
#if KICKOS_KERNEL_CORES > 1
            return t->rq_prio;
#else
            return t->prio;
#endif
        }

#if KICKOS_KERNEL_CORES > 1
        // A started core's cell is its bitmap's top plus one, kept so by every bitmap edit, so a
        // placer never reads a level a span with no pass has already moved. An edit that leaves
        // the top where it was stores nothing. `top_of` is any bitmap whose top bit is the level:
        // a started core's own bitmap is never empty, its running thread being on it.
        inline __attribute__((always_inline)) void publish_top(KernelCore c, uint32_t top_of)
        {
            Kernel& k = kernel();
            if (k.current(c) != nullptr)
            {
                KICKOS_DEBUG_ASSERT(top_of != 0);
                k.sched_out[c].level.store(static_cast<uint8_t>(32 - __builtin_clz(top_of)));
            }
        }
#endif

        void rq_push(Thread* t, bool front)
        {
            KernelCore const c = queue_core_of(t);
            uint32_t const key = rq_key(t);
            List& l = kernel().ready[c][key];
            if (front)
            {
                l.push_front(&t->link);
            }
            else
            {
                l.push_back(&t->link);
            }
#if KICKOS_KERNEL_CORES > 1
            uint32_t const bm = kernel().ready_bitmap[c];
            kernel().ready_bitmap[c] = bm | (1u << key);
            // The top rises to `key` exactly when no bit at or above it was set.
            if ((bm >> key) == 0)
            {
                publish_top(c, 1u << key);
            }
#else
            kernel().ready_bitmap[c] |= (1u << key);
#endif
        }

        void rq_remove(Thread* t)
        {
            KernelCore const c = queue_core_of(t);
            List& l = kernel().ready[c][rq_key(t)];
            l.unlink(&t->link);
            if (l.empty())
            {
#if KICKOS_KERNEL_CORES > 1
                uint32_t const key = rq_key(t);
                uint32_t const bm = kernel().ready_bitmap[c] & ~(1u << key);
                kernel().ready_bitmap[c] = bm;
                // The top falls exactly when `key` was it.
                if ((bm >> key) == 0)
                {
                    publish_top(c, bm);
                    kernel().count_level(c, key);
                }
#else
                kernel().ready_bitmap[c] &= ~(1u << rq_key(t));
#endif
            }
        }

        [[gnu::hot]]
        void rq_rotate(Thread* t)
        {
            List& l = kernel().ready[queue_core_of(t)][rq_key(t)];
            if (l.head == l.tail)
            {
                return;
            }
            l.unlink(&t->link);
            l.push_back(&t->link);
        }

        bool rq_first(Thread const* t)
        {
            return kernel().ready[queue_core_of(t)][rq_key(t)].head == &t->link;
        }

        // Behind its equals, its next run on a whole slice.
        void turn_end(Thread* t)
        {
            rq_rotate(t);
            t->slice_left_ns = 0;
        }

#if KICKOS_KERNEL_CORES > 1
        // A thread a peer core is running, and a peer core's idle fallback, are reserved to
        // that core.
        bool available_to(Thread const* t, KernelCore core)
        {
            // On on_cpu, not current: inside one exception current runs ahead of the frame the
            // core stands on, and only a victim whose frame is live must lose the core first.
            if (t == kernel().on_cpu[core] and thread_slay_claim_pending(t))
            {
                return false;
            }
            if (t == kernel().current(core))
            {
                // Re-masking a running thread is what stops its own core picking it again;
                // reschedule() switches it away rather than unlinking it.
                return sched_placeable_on(t, core);
            }
            // RUNNING and `current` can disagree across a deferred switch, so a thread still
            // on this core's own queue can read RUNNING while this core runs something else;
            // idle is reachable here the same way, before its core has seated it.
            if (t->state == ThreadState::RUNNING)
            {
                return false;
            }
            if (t->prio == KICKOS_PRIO_IDLE and t != kernel().idle(core))
            {
                return false;
            }
            // A core that reaches the end of the scan takes kernel().idle(core) unconditionally
            // below, and add_idle gives idle exactly this core's bit, so the scan cannot hand
            // idle to a peer either.
            return sched_placeable_on(t, core);
        }

        // A core that has not started takes no doorbell it can act on: its own start picks
        // what it already holds.
        inline bool started(uint32_t core)
        {
            return kernel().sched_out[core].level.load() != 0;
        }

        // The priority this core's next pass seats if nothing arrives, `t` excluded, or -1. Read
        // only by the core that holds `t`: a peer's level is its cell (sched_effective_level).
        int level(uint32_t core, Thread const* t)
        {
            uint32_t bm = kernel().ready_bitmap[core];
            if (t != nullptr and t->queue_core == core)
            {
                List const& l = kernel().ready[core][rq_key(t)];
                if (l.head == &t->link and l.tail == &t->link)
                {
                    bm &= ~(1u << rq_key(t));
                }
            }
            return top_prio(bm);
        }
#endif
    }

    [[gnu::hot]]
    Thread* policy_pick_next()
    {
#if KICKOS_KERNEL_CORES > 1
        KernelCore const core = kickos_kernel_core();
        uint32_t bm = kernel().ready_bitmap[core];
        int p = top_prio(bm);
        while (p >= 0)
        {
            for (ListNode* n = kernel().ready[core][p].head; n != nullptr; n = n->next)
            {
                Thread* const t = thread_of(n);
                if (available_to(t, core))
                {
                    return t;
                }
            }
            bm &= ~(1u << static_cast<uint32_t>(p));
            p = top_prio(bm);
        }
        return kernel().idle(core);
#else
        KernelCore const core = kickos_kernel_core();
        int p = top_prio(kernel().ready_bitmap[core]);
        if (p < 0)
        {
            return kernel().idle(core);
        }
        return thread_of(kernel().ready[core][p].head);
#endif
    }

    [[gnu::hot]]
    bool policy_sliced(Thread const* t)
    {
        return t->policy == Policy::RR and t->quantum_ns > 0;
    }

    [[gnu::hot]]
    void policy_on_ready(Thread* t, bool lowered)
    {
        // A slice that ran out under a lent priority was followed by another, so a thread put
        // back ahead of its equals on one could keep the core from them for good.
        rq_push(t, lowered
                       and (not policy_sliced(t)
                            or (t->slice_left_ns != 0 and not t->slice_lent)));
    }

    [[gnu::hot]]
    void policy_on_remove(Thread* t)
    {
        rq_remove(t);
        // A park or an exit gives up the slice. READY or RUNNING here is a re-seat (priority
        // change or cross-core move), which re-adds at once and keeps it.
        if (t->state != ThreadState::READY and t->state != ThreadState::RUNNING)
        {
            t->slice_left_ns = 0;
        }
    }

    [[gnu::hot]]
    void policy_on_yield(Thread* t)
    {
        rq_rotate(t);
        if (policy_pick_next() != t)
        {
            t->slice_left_ns = 0;
            kernel().slice_end_ns[kickos_kernel_core()] = 0;
        }
    }

    void policy_on_slice_expire(Thread* t, uint64_t now)
    {
        turn_end(t);
        kernel().slice_end_ns[kickos_kernel_core()] = 0;
        // With no peer, reschedule() keeps t running and no switch starts its next slice.
        if (policy_pick_next() == t)
        {
            policy_on_switch_in(t, now);
        }
    }

    void policy_on_switch_in(Thread* t, uint64_t now)
    {
        bool const lent = t->prio != t->base_prio;
        if (t->slice_left_ns == 0 or (t->slice_lent and not lent))
        {
            t->slice_left_ns = t->quantum_ns;
            if (t->slice_left_ns < KICKOS_TIMER_MIN_DELTA_NS)
            {
                t->slice_left_ns = static_cast<uint32_t>(KICKOS_TIMER_MIN_DELTA_NS);
            }
            t->slice_lent = lent;
        }
        kernel().slice_end_ns[kickos_kernel_core()] = now + t->slice_left_ns;
    }

    void policy_on_switch_out(Thread* t)
    {
        uint64_t& end = kernel().slice_end_ns[kickos_kernel_core()];
        // A thread that parked or exited gave its slice up already.
        if (t->state == ThreadState::RUNNING)
        {
            uint64_t const now = ktime_now();
            // A rest the timer cannot time is no rest: kept, a thread preempted again and again
            // inside the min delta would never use it up.
            if (now + KICKOS_TIMER_MIN_DELTA_NS > end)
            {
                turn_end(t);
            }
            else
            {
                t->slice_left_ns = static_cast<uint32_t>(end - now);
                // Ahead of its equals at its own priority, it is already using its turn there: a
                // whole slice at its resume would make one of them wait for two.
                if (t->slice_lent and rq_key(t) == t->base_prio and rq_first(t))
                {
                    t->slice_lent = false;
                }
            }
        }
        end = 0;
    }

    [[gnu::hot]]
    uint64_t policy_next_timed_event()
    {
        uint64_t const end = kernel().slice_end_ns[kickos_kernel_core()];
        if (end == 0)
        {
            return UINT64_MAX;
        }
        return end;
    }

#if KICKOS_KERNEL_CORES > 1
    // The core has seated its first thread, and from here its cell follows its bitmap.
    void policy_on_start(KernelCore core)
    {
        publish_top(core, kernel().ready_bitmap[core]);
    }

    // Placement invariant: a READY thread never waits behind equal or higher priority while
    // a started core in its mask has a strictly lower level, including equal priority when
    // the mask is wide (a same-core handoff is had by pinning instead). The home core takes
    // it wherever it is strictly below, even with a lower core elsewhere; else the lowest
    // level of the others does, ties going to the lowest index.
    SchedPlacement policy_place(Thread const* t, uint32_t home, Held held)
    {
        int const prio = t->prio;
        if (started(home) and sched_placeable_on(t, home))
        {
            int lvl = 0;
            if (home == t->queue_core)
            {
                lvl = level(home, t);
            }
            else
            {
                lvl = sched_effective_level(home, held);
            }
            if (lvl < prio)
            {
                return {home, true};
            }
        }
        uint32_t best = home;
        int best_lvl = prio;
        for (uint32_t c = 0; c < KICKOS_KERNEL_CORES; c++)
        {
            if (c == home or not sched_placeable_on(t, c))
            {
                continue;
            }
            // What is on its way to a core only raises it, so a cell already at the best
            // cannot beat it, and a zero cell is a core not started.
            int const cell = static_cast<int>(kernel().sched_out[c].level.load()) - 1;
            if (cell < 0 or cell >= best_lvl)
            {
                continue;
            }
            int const lvl = sched_effective_level(c, held);
            if (lvl < best_lvl)
            {
                best = c;
                best_lvl = lvl;
            }
        }
        return {best, best != home};
    }

    // The same invariant seen from a core whose level fell: the first thread, from the top,
    // that waits on `holder` behind equal or higher priority and ranks strictly above
    // `target`. A RUNNING read is refused, not asserted: it can be a current across a
    // deferred switch. A pending slay claim stays, since its core owes it the pass.
    Thread* policy_push_candidate(KernelCore holder, uint32_t target, Held held)
    {
        int const floor = sched_effective_level(target, held);
        uint32_t bm = kernel().ready_bitmap[holder];
        if (floor >= 0)
        {
            bm &= ~((2u << static_cast<uint32_t>(floor)) - 1u);
        }
        int p = top_prio(bm);
        while (p > KICKOS_PRIO_IDLE)
        {
            for (ListNode* n = kernel().ready[holder][p].head; n != nullptr; n = n->next)
            {
                Thread* const t = thread_of(n);
                if (t == kernel().current(holder) or t->state != ThreadState::READY
                    or thread_slay_claim_pending(t) or not sched_placeable_on(t, target))
                {
                    continue;
                }
                if (level(holder, t) >= p)
                {
                    return t;
                }
            }
            bm &= ~(1u << static_cast<uint32_t>(p));
            p = top_prio(bm);
        }
        return nullptr;
    }

    // Resumes where the last answer left `walk`, so one pass visits each READY thread in the
    // band once: O(threads in the band + priority levels).
    Thread* policy_declined(KernelCore core, int above, SchedWalk* walk)
    {
        while (true)
        {
            ListNode* n = nullptr;
            int p = KICKOS_PRIO_IDLE;
            if (walk->next != nullptr)
            {
                n = &walk->next->link;
                p = static_cast<int>(rq_key(walk->next));
            }
            else
            {
                if (walk->below <= above + 1)
                {
                    return nullptr;
                }
                uint32_t bm = kernel().ready_bitmap[core];
                if (walk->below < 32)
                {
                    bm &= (1u << static_cast<uint32_t>(walk->below)) - 1u;
                }
                if (above >= 0)
                {
                    bm &= ~((2u << static_cast<uint32_t>(above)) - 1u);
                }
                p = top_prio(bm);
                if (p <= KICKOS_PRIO_IDLE)
                {
                    return nullptr;
                }
                n = kernel().ready[core][p].head;
            }
            for (; n != nullptr; n = n->next)
            {
                Thread* const t = thread_of(n);
                if (t != kernel().current(core) and t->state == ThreadState::READY
                    and not thread_slay_claim_pending(t) and (t->affinity & ~(1u << core)) != 0)
                {
                    walk->next = nullptr;
                    if (n->next != nullptr)
                    {
                        walk->next = thread_of(n->next);
                    }
                    else
                    {
                        walk->below = p;
                    }
                    return t;
                }
            }
            walk->next = nullptr;
            walk->below = p;
        }
    }
#endif
}
