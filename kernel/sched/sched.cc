// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ready structure is policy-owned, never this file's.

#include <kickos/aspace.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
#include <kickos/start_watch.h>
#include <kickos/cap.h>
#include <kickos/console_tx.h>
#include <kickos/debug.h>
#include <kickos/kernel.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/domain.h>
#include <kickos/image.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/time.h>
#include <kickos/irqlock.h>
#include <kickos/klock.h>
#include <kickos/ustack.h>

#include <kickos/sys/abi.h>

namespace kickos
{
#if KICKOS_ARCH_SIM
    InstanceLocal<uint32_t> sim_self_seat = {};
#endif

    namespace
    {

#if KICKOS_KERNEL_CORES > 1
#define SCHED_HOME_FOR(t, asker) ::kickos::sched_home_for((t), (asker))
#else
#define SCHED_HOME_FOR(t, asker) ((void)(t), (asker))
#endif

#if KICKOS_KERNEL_CORES > 1
        // Onto `home`'s own structure: sound for the calling core's, and for a core that has not
        // started (add_idle).
        void link_ready(Thread* t, uint32_t home)
        {
            KICKOS_DEBUG_ASSERT(sched_placeable_on(t, home));
            t->queue_core = static_cast<uint8_t>(home);
            t->rq_prio = t->prio;
            policy_on_ready(t);
        }

        void ring_stage(uint32_t to, uint16_t entry)
        {
            Kernel& k = kernel();
            uint32_t const me = kickos_kernel_core();
            uint32_t const s = k.sched_out[me].staged[to];
            KICKOS_DEBUG_ASSERT(s - k.sched_in[to].tail[me].load() <= k.sched_ring_mask());
            k.sched_ring(me, to)[s & k.sched_ring_mask()] = entry;
            k.sched_out[me].staged[to] = s + 1u;
            k.sched_out[me].raise = k.sched_out[me].raise | (1u << to);
            k.count_level(to, k.threads.slots()[entry & ~SCHED_ENTRY_RESEAT].prio);
        }

        __attribute__((noinline)) void hand_to(Thread* t, uint32_t home)
        {
            Kernel& k = kernel();
            KICKOS_DEBUG_ASSERT(sched_placeable_on(t, home));
            KICKOS_DEBUG_ASSERT(k.threads.index_of(t) >= 0);
            t->queue_core = static_cast<uint8_t>(home);
            t->state.to<ThreadState::HANDED>();
            ring_stage(home, static_cast<uint16_t>(t - &k.threads.slots()[0]));
        }

        // The one place a thread enters a ready structure, and only the calling core's, `me`: a
        // thread bound for a peer is HANDED and staged toward it, and that peer links it at its
        // drain. Inline, so a wake to its waker's core costs no frame beyond the link's.
        inline __attribute__((always_inline)) void publish_ready(Thread* t, uint32_t home,
                                                                  uint32_t me)
        {
            if (home == me)
            {
                link_ready(t, home);
                return;
            }
            hand_to(t, home);
        }

        // Linked on this core's own structure, so a request about it is applied here and now.
        inline bool linked_here(Thread const* t, uint32_t me)
        {
            return (t->state == ThreadState::READY or t->state == ThreadState::RUNNING)
                   and t->queue_core == me;
        }

        // A request that `t`'s priority, mask or claim be re-read by the core it is linked on or
        // headed to, for a thread not linked here: one linked on a peer, or handed toward one.
        // Any other re-reads the fields wherever it next moves. The request carries no value, and
        // the byte keeps a second one out of every ring until the first is retired.
        void ring_reseat(Thread* t, uint32_t me)
        {
            Kernel& k = kernel();
            bool const linked =
                t->state == ThreadState::READY or t->state == ThreadState::RUNNING;
            if (not linked and t->state != ThreadState::HANDED)
            {
                return;
            }
            // Here also for a thread whose entry is in flight already.
            k.count_level(t->queue_core, t->prio);
            if (not linked and t->queue_core == me)
            {
                return;
            }
            KICKOS_DEBUG_ASSERT(t->queue_core != me);
            KICKOS_DEBUG_ASSERT(k.threads.index_of(t) >= 0);
            if (t->reseat_owed != 0)
            {
                return;
            }
            t->reseat_owed = 1u;
            ring_stage(t->queue_core,
                       static_cast<uint16_t>(SCHED_ENTRY_RESEAT | (t - &k.threads.slots()[0])));
        }

        // Moves READY `t`, linked here, to where the policy's placement invariant puts it.
        // Returns this core's bit when its next pass takes it: a peer `t` is staged toward is
        // raised by the flush that publishes the entry.
        uint32_t place(Thread* t, uint32_t me, Held held)
        {
            KICKOS_DEBUG_ASSERT(t->state == ThreadState::READY and t->queue_core == me);
            SchedPlacement const p = policy_place(t, sched_home_for(t, me), held);
            if (p.core != me)
            {
                policy_on_remove(t);
                publish_ready(t, p.core, me);
            }
            if (not p.below)
            {
                return 0;
            }
            if (p.core != me)
            {
                return 0;
            }
            return 1u << me;
        }

        // For a thread made READY with no pass of this core to follow. A HANDED one is its
        // target's to place. Out of line: inlined, it deepens resched_after_wake's frame on the
        // trap chain.
        __attribute__((noinline)) void place_and_ask(Thread* t, uint32_t me, Held held)
        {
            if (t->state == ThreadState::HANDED)
            {
                return;
            }
            (void)place(t, me, held);
        }

        // `me` now runs below what it ran or was counted at, so a peer may hold a thread `me` would
        // take: every started peer whose level exceeds this core's is asked, and re-reads this
        // core's level over its own structure before it moves anything.
        void drop_scan(uint32_t me, Held held)
        {
            Kernel& k = kernel();
            SchedOut& out = k.sched_out[me];
            int const mine = sched_effective_level(me, held);
            k.counted_prio[me] = static_cast<uint8_t>(mine);
            for (uint32_t h = 0; h < KICKOS_KERNEL_CORES; h++)
            {
                if (h == me or k.sched_out[h].level.load() == 0
                    or sched_effective_level(h, held) <= mine)
                {
                    continue;
                }
                out.drop_asked[h] = out.drop_asked[h].load() + 1u;
                out.raise = out.raise | (1u << h);
            }
        }

        // One thread per asking core, re-validated now: the asker's level may have risen since
        // it asked. The flush raises every core a thread was staged toward.
        void push_take(KernelCore me, Held held)
        {
            Kernel& k = kernel();
            SchedIn& in = k.sched_in[me];
            for (uint32_t c = 0; c < KICKOS_KERNEL_CORES; c++)
            {
                uint32_t const asked = k.sched_out[c].drop_asked[me].load();
                if (c == me or asked == in.drop_took[c].load())
                {
                    continue;
                }
                in.drop_took[c].store(asked);
                Thread* const t = policy_push_candidate(me, c, held);
                if (t == nullptr)
                {
                    continue;
                }
                policy_on_remove(t);
                publish_ready(t, c, me);
            }
        }

        // A pass seating above what this core ran declines every READY thread here ranked above
        // it and at or below `next`: each expected this pass, and none was placed against `next`.
        void place_declined(Thread const* next, Thread const* woken, KernelCore me, Held held)
        {
            Kernel& k = kernel();
            SchedWalk walk{next->rq_prio + 1, nullptr};
            while (true)
            {
                Thread* const t = policy_declined(me, k.seated_prio[me], &walk);
                if (t == nullptr)
                {
                    return;
                }
                if (t != woken and t != next)
                {
                    (void)place(t, me, held);
                }
            }
        }

        inline void seat_level(Thread const* next, uint32_t me, Held held)
        {
            Kernel& k = kernel();
            uint8_t const counted = k.counted_prio[me];
            // What is still on its way here keeps this core as high as it was counted.
            if (next->rq_prio < k.seated_prio[me]
                or (next->rq_prio < counted and sched_effective_level(me, held) < counted))
            {
                drop_scan(me, held);
            }
            k.seated_prio[me] = next->rq_prio;
        }

        // A thread whose mask no longer names this core is handed on unlinked. `place_it` is false
        // at start, whose own pass declines what it holds below the thread it seats.
        void ring_apply(uint16_t entry, KernelCore me, bool place_it, Held held)
        {
            Kernel& k = kernel();
            Thread* const t = &k.threads.slots()[entry & ~SCHED_ENTRY_RESEAT];
            if ((entry & SCHED_ENTRY_RESEAT) != 0)
            {
                // Linked on a peer since the request: the byte kept any later request out of
                // every ring, so the entry follows the thread and keeps it. A thread still HANDED
                // is re-read by the link ahead of it, and a parked or dead one by what next
                // readies it.
                if (not linked_here(t, me))
                {
                    if (t->state == ThreadState::READY or t->state == ThreadState::RUNNING)
                    {
                        ring_stage(t->queue_core, entry);
                        return;
                    }
                    t->reseat_owed = 0;
                    return;
                }
                t->reseat_owed = 0;
                uint8_t const old = t->rq_prio;
                if (t->prio != old)
                {
                    policy_on_remove(t);
                    t->rq_prio = t->prio;
                    policy_on_ready(t, t->rq_prio < old);
                }
                if (t->state == ThreadState::RUNNING)
                {
                    // A raise is never a drop; a lowering leaves the record high for the pass that
                    // follows, which also switches `t` away if its mask or claim now refuses it.
                    if (k.current(me) == t and t->rq_prio > old)
                    {
                        k.seated_prio[me] = t->rq_prio;
                    }
                    return;
                }
                if (place_it)
                {
                    (void)place(t, me, held);
                }
                return;
            }
            KICKOS_DEBUG_ASSERT(t->state == ThreadState::HANDED and t->queue_core == me);
            if (not sched_placeable_on(t, me))
            {
                publish_ready(t, sched_home_for(t, me), me);
                return;
            }
            t->state.to<ThreadState::READY>();
            link_ready(t, me);
            if (place_it)
            {
                (void)place(t, me, held);
            }
        }

        // Applies at most `budget` entries toward `me`, one per producer in turn from the cursor
        // and in order within a ring. Returns whether any is left.
        bool ring_drain(KernelCore me, uint32_t budget, bool place_it, Held held)
        {
            Kernel& k = kernel();
            SchedIn& in = k.sched_in[me];
            uint32_t p = in.cursor;
            uint32_t applied = 0;
            uint32_t dry = 0;
            while (dry < KICKOS_KERNEL_CORES)
            {
                uint32_t const from = p;
                p = p + 1u;
                if (p == KICKOS_KERNEL_CORES)
                {
                    p = 0;
                }
                uint32_t const tail = in.tail[from].load();
                if (from == me or tail == k.sched_out[from].head[me].load())
                {
                    dry++;
                    continue;
                }
                if (applied == budget)
                {
                    in.cursor = static_cast<uint8_t>(from);
                    return true;
                }
                uint16_t const entry = k.sched_ring(from, me)[tail & k.sched_ring_mask()];
                // Retired before its thread is written, or a hand-on counts it twice.
                in.tail[from].store(tail + 1u);
                ring_apply(entry, me, place_it, held);
                applied++;
                dry = 0;
            }
            in.cursor = static_cast<uint8_t>(p);
            return false;
        }
#else
        inline void publish_ready(Thread* t, uint32_t, uint32_t)
        {
            policy_on_ready(t);
        }
#endif

        // Whether core `me` holds `t`'s registers. At one core nothing records it, and a rebuild
        // assumes the frame parked.
        inline bool frame_live_on([[maybe_unused]] Thread const* t, [[maybe_unused]] KernelCore me)
        {
#if KICKOS_KERNEL_CORES > 1
            return t == kernel().on_cpu[me];
#else
            return false;
#endif
        }

        inline __attribute__((always_inline)) void seat_running(Thread* next, KernelCore me)
        {
            kernel().current(me) = next;
#if defined(KICKOS_ARCH_CURRENT_ONE_READ)
            arch_current_store(next);
#endif
            next->state.to<ThreadState::RUNNING>();
#if KICKOS_ARCH_SIM
            sim_self_seat.get() = next->lock_id;
#endif
        }

        // prev is the published thread and may already differ from the executing one after a
        // deferred switch. Keep this inline for timing. Use the core ID only before
        // arch_switch; the thread may resume elsewhere.
        inline __attribute__((always_inline)) void switch_book(Thread* next, KernelCore me,
                                                               Held held)
        {
            Thread* prev = kernel().current(me);
#if KICKOS_KERNEL_CORES > 1
            Thread* displaced = nullptr;
#endif
            if (kernel().slice_end_ns[me] != 0)
            {
                policy_on_switch_out(prev);
            }
            if (prev->state == ThreadState::RUNNING)
            {
                prev->state.to<ThreadState::READY>();
#if KICKOS_KERNEL_CORES > 1
                // The first moment a running thread can move: until this store it IS running,
                // and a mask that narrowed under it is honoured here. A slain thread stays for
                // the self-owed pass that claims it, unless its mask no longer admits this core.
                bool const slain = thread_slay_claim_pending(prev);
                if ((prev->affinity & ~(1u << me)) != 0
                    and (not slain or not sched_placeable_on(prev, me)))
                {
                    displaced = prev;
                }
                if (slain)
                {
                    klock_resched_self();
                }
#endif
            }
            seat_running(next, me);
            next->switch_count.store(next->switch_count.load() + 1u);
            // What the incoming thread may touch is installed here and nowhere else.
            (void)aspace_activate_for(next);
            next->mpu.apply();
#if KICKOS_KERNEL_CORES > 1
            if (displaced != nullptr)
            {
                (void)place(displaced, me, held);
            }
            seat_level(next, me, held);
#endif
            // After the seating, or its cost eats the slice. A slice whose switch lands later, at
            // the arch's landing hook or at this interrupt's exit, starts there: what runs before
            // that point is charged to no slice.
            kernel().switch_landing_owed[me] = 0;
            if (not policy_sliced(next))
            {
                ktime_rearm(next, held);
            }
            else if (KICKOS_ARCH_SWITCH_LANDS_LATER or arch_in_isr() != 0)
            {
                kernel().switch_landing_owed[me] = 1;
            }
            else
            {
                ktime_slice_start(next, held);
            }
            // Redirect only the incoming context before arch_switch; deferred switches
            // overwrite the outgoing context with live registers. dying prevents
            // restarting cap_teardown after it releases IrqLock between chunks.
            if (thread_slay_claim_pending(next))
            {
                // available_to alone keeps a slain thread whose frame the core holds from here.
                KICKOS_DEBUG_ASSERT(not frame_live_on(next, me));
                arch_ctx_redirect(&next->ctx, kickos_thread_slay_exit, next->stack_base,
                                  next->stack_size);
                // The claim has fired: a pass taken before the stub's first instruction must
                // keep this frame, or two victims on one core swap it at every pass.
                next->dying = true;
            }
#if KICKOS_ARCH_HAS_IPC_FASTPATH
            // A fastpath-parked thread has no kernel continuation to hand wait_result back
            // through, so this switch is the last place the result can reach its saved frame.
            if (next->call_frame_parked != 0)
            {
                next->call_frame_parked = 0;
                arch_ctx_set_syscall_result(&next->ctx,
                                            static_cast<uint32_t>(next->wait_result));
            }
#endif
        }

        // The pass that claims a slain `current` whose context the switcher holds saved: a switch,
        // into that thread itself where it is still the one to run. Returns the context to resume,
        // or nullptr where nothing is runnable.
        struct arch_context* claim_current(KernelCore cpu, Held held)
        {
            Thread* const next = policy_pick_next();
            if (next == nullptr)
            {
                return nullptr;
            }
            switch_book(next, cpu, held);
            return &kernel().current(cpu)->ctx;
        }

        // Returns the context to resume, or nullptr when containment is refused.
        extern "C" struct arch_context* kickos_thread_contain_wild_stack(
            struct arch_context* offender, char const** slain_name)
        {
            if (offender == nullptr)
            {
                return nullptr;
            }
            IrqLock lock;
            Kernel& k = kernel();
            KernelCore const cpu = kickos_kernel_core();
            if (k.current(cpu) == nullptr)
            {
                return nullptr;
            }
            // A context no slot owns is the boot context or a freed one, and neither is a
            // thread to contain.
            Thread* const bad = sched::context_owner(offender, lock);
            if (bad == nullptr)
            {
                return nullptr;
            }
            thread_cancel_kind(bad, CANCEL_SLAY, lock);
            // Contain only after slay succeeds; switch_book must rebuild the stale context.
            if (not thread_slay_claim_pending(bad))
            {
                return nullptr;
            }
            // Read here while the slot is still the slain thread's: its teardown runs only
            // once the caller resumes it.
            if (slain_name != nullptr)
            {
                *slain_name = bad->name;
            }
            // A switch booked before the trap has already moved `current` off the offender
            // and stashed the incoming thread's regions.
            if (k.current(cpu) == bad)
            {
                return claim_current(cpu, lock);
            }
            return &k.current(cpu)->ctx;
        }

        extern "C" struct arch_context* kickos_thread_claim_deferred(struct arch_context* victim)
        {
            if (victim == nullptr)
            {
                return nullptr;
            }
            IrqLock lock;
            KernelCore const cpu = kickos_kernel_core();
            Thread* const t = sched::context_owner(victim, lock);
            if (t == nullptr or kernel().current(cpu) != t or not thread_slay_claim_pending(t))
            {
                return nullptr;
            }
            return claim_current(cpu, lock);
        }

        void switch_to(Thread* next, KernelCore me, Held held)
        {
            Thread* prev = kernel().current(me);
            switch_book(next, me, held);
            // Hold the kernel lock until the outgoing frame is saved.
            // The thread carries its nesting depth across the switch.
            uint32_t const klock_depth = klock_detach();
            arch_switch(&prev->ctx, &next->ctx);
            klock_attach(klock_depth);
        }

        // Above one core a pass places what it made READY and did not take: the woken thread
        // and the ones it declined here, the displaced one in switch_book. A parked or exiting
        // thread is placed by whatever readies it next.
        [[gnu::hot]]
        void pick_and_seat(Thread* woken, Held held)
        {
            KernelCore const me = kickos_kernel_core();
            Thread* next = policy_pick_next();
#if KICKOS_KERNEL_CORES > 1
            if (woken != nullptr and next != woken and woken->state != ThreadState::HANDED)
            {
                (void)place(woken, me, held);
            }
            if (next->rq_prio > kernel().seated_prio[me])
            {
                place_declined(next, woken, me, held);
            }
            if (next == kernel().current(me))
            {
                seat_level(next, me, held);
                return;
            }
#else
            (void)woken;
            if (next == kernel().current(me))
            {
                return;
            }
#endif
            switch_to(next, me, held);
        }
    }

#if KICKOS_KERNEL_CORES > 1
    // Exact under the kernel lock, which every producer stages under and every core changes its
    // bitmap under. The TCB and not the entry is read, a later request being free to move `prio`
    // while the entry is in flight.
    int sched_effective_level(uint32_t core, Held)
    {
        Kernel const& k = kernel();
        int lvl = static_cast<int>(k.sched_out[core].level.load()) - 1;
        for (uint32_t p = 0; p < KICKOS_KERNEL_CORES; p++)
        {
            uint32_t const end = k.sched_out[p].staged[core];
            for (uint32_t i = k.sched_in[core].tail[p].load(); i != end; i++)
            {
                uint16_t const e = k.sched_ring(p, core)[i & k.sched_ring_mask()];
                Thread const* const x = &k.threads.slots()[e & ~SCHED_ENTRY_RESEAT];
                if (x->queue_core == core and x->prio > lvl
                    and (x->state == ThreadState::HANDED or x->state == ThreadState::READY
                         or x->state == ThreadState::RUNNING))
                {
                    lvl = x->prio;
                }
            }
        }
        return lvl;
    }

    void sched_flush_owed(uint32_t me)
    {
        SchedOut& out = kernel().sched_out[me];
        uint32_t const targets = out.raise;
        out.raise = 0;
        for (uint32_t to = 0; to < KICKOS_KERNEL_CORES; to++)
        {
            if ((targets & (1u << to)) != 0)
            {
                out.head[to].store(out.staged[to]);
            }
        }
        klock_resched_ask(targets);
    }
#endif

    namespace sched
    {

        Thread* context_owner(struct arch_context const* ctx, Held)
        {
            Kernel& k = kernel();
            for (int s = 0; s < k.threads.next; s++)
            {
                if (&k.threads.slots()[s].ctx == ctx)
                {
                    return &k.threads.slots()[s];
                }
            }
            return nullptr;
        }

        void init()
        {
            // No ready-structure reset here: policy-owned, and zeroed with the BSS instance.
            Kernel& k = kernel();
            KernelCore const me = kickos_kernel_core();
            k.current(me) = nullptr;
#if defined(KICKOS_ARCH_CURRENT_ONE_READ)
            arch_current_store(nullptr);
#endif
            k.idle(me) = nullptr;
            k.live = 0;
        }

        void add(Thread* t, [[maybe_unused]] Held held)
        {
            KICKOS_ASSERT_EXCLUSION_HELD();
            KernelCore const me = kickos_kernel_core();
            t->state.to<ThreadState::READY>();
            if (t->prio == KICKOS_PRIO_IDLE)
            {
#if KICKOS_KERNEL_CORES > 1
                // Set before publishing: the boot core's idle is seated by the same rule
                // add_idle uses for a peer's, and publish_ready asserts the home is inside it.
                t->affinity = 1u << me;
#endif
                publish_ready(t, me, me);
                kernel().idle(me) = t;
            }
            else
            {
                publish_ready(t, SCHED_HOME_FOR(t, me), me);
                kernel().live++;
#if KICKOS_KERNEL_CORES > 1
                // A thread handed to a peer is placed by that peer's drain.
                place_and_ask(t, me, held);
#endif
            }
        }

#if KICKOS_KERNEL_CORES > 1
        void add_idle(Thread* t, KernelCore core)
        {
            IrqLock lock;
            t->state.to<ThreadState::READY>();
            // Exactly this core's bit. pick_next's unconditional idle fallback, not this, is
            // what guarantees an isolated core still has an idle thread; this only keeps idle
            // inside the affinity invariant every reader of the field relies on.
            t->affinity = 1u << core;
            // The one sanctioned cross-home link, sound because the target core has not started:
            // nothing there can be picking while this writes. Idle is outside the pool, so no
            // ring can name it.
            link_ready(t, core);
            kernel().idle(core) = t;
        }
#endif

#if KICKOS_KERNEL_CORES > 1
        void set_affinity(Thread* t, uint32_t mask)
        {
            IrqLock lock;
            KernelCore const me = kickos_kernel_core();
            if (t->affinity == mask)
            {
                return;
            }
            t->affinity = mask;
            if (not linked_here(t, me))
            {
                ring_reseat(t, me);
                return;
            }
            // klock_resched_ask cannot reach the caller's own core, so a thread this core must
            // take or give up is moved by this core's pass, taken here.
            if (t->state == ThreadState::READY)
            {
                if (place(t, me, lock) == (1u << me))
                {
                    reschedule(nullptr, lock);
                }
                return;
            }
            // RUNNING is published with the current seat of the core running it.
            [[maybe_unused]] Thread const* const seated = kernel().current(me);
            KICKOS_DEBUG_ASSERT(seated == t);
            if (not sched_placeable_on(t, me))
            {
                reschedule(nullptr, lock);
            }
        }

        void reseat(Thread* t, Held)
        {
            KICKOS_ASSERT_EXCLUSION_HELD();
            uint32_t const me = kickos_kernel_core();
            if (linked_here(t, me))
            {
                klock_resched_self();
                return;
            }
            ring_reseat(t, me);
        }
#endif

        void start()
        {
            IrqLock lock;
            KernelCore const me = kickos_kernel_core();
#if KICKOS_KERNEL_CORES > 1
            // Everything handed here before this core started, once per boot.
            (void)ring_drain(me, UINT32_MAX, false, lock);
#endif
            Thread* first = policy_pick_next();
            seat_running(first, me);
#if KICKOS_KERNEL_CORES > 1
            kernel().on_cpu[me] = first;
            policy_on_start(me);
#endif
            struct arch_aspace* const rspace = aspace_activate_for(first);
            // At one core a spaceless first thread would keep the bring-up root, whose
            // supervisor-only low half no user-page guard polices.
            if (rspace == nullptr)
            {
                aspace_install_boot();
            }
            first->mpu.apply();
            if (policy_sliced(first))
            {
                ktime_slice_start(first, lock);
            }
            else
            {
                ktime_rearm(first, lock);
            }
#if KICKOS_KERNEL_CORES > 1
            // A core that starts declines what it holds below `first`, and its level falls from
            // nothing to `first`.
            place_declined(first, nullptr, me, lock);
            kernel().seated_prio[me] = first->rq_prio;
            drop_scan(me, lock);
#endif
            // Dropped by hand: arch_start may never return, or switch at the IrqLock's release.
            klock_drop();
#if KICKOS_KERNEL_CORES > 1
            sched_flush(me);
#endif
            arch_start(&kernel().boot(me), &first->ctx);
        }

        [[gnu::hot]]
        void reschedule(Thread* woken, Held held)
        {
            KICKOS_ASSERT_EXCLUSION_HELD();
            pick_and_seat(woken, held);
        }

#if KICKOS_ARCH_HAS_IPC_FASTPATH
        [[gnu::hot]]
        struct arch_context* switch_prepare(Thread* next, Held held)
        {
            KICKOS_ASSERT_EXCLUSION_HELD();
            switch_book(next, kickos_kernel_core(), held);
            return &next->ctx;
        }
#endif

        void yield()
        {
            IrqLock lock;
            policy_on_yield(current());
            reschedule(nullptr, lock);
        }

        [[gnu::hot]]
        void detach_current(Thread* c, Held)
        {
            KICKOS_ASSERT_EXCLUSION_HELD();
            // Blocking is legal only from thread context: from an ISR the switch defers and
            // the supposedly blocked thread keeps running.
            if (arch_in_isr())
            {
                kpanic(diag::kBlockInIsr);
            }
            // A booked switch has moved `current` to the thread it lands on already.
            KICKOS_ASSERT(c == sched::current());
            policy_on_remove(c);
        }

        [[gnu::hot]]
        bool wake_no_resched(Thread* t, Held held)
        {
            KICKOS_ASSERT_EXCLUSION_HELD();
            // The unpark funnel, and so the one place a timed wait's deadline is dropped.
            // Never in wq_pop_highest: a CALL_SEND_WAIT caller popped there migrates park to
            // park, and a cancel there would strip the deadline spanning both call phases.
            if (t->on_timer)
            {
                ktime_deadline_cancel(t, held);
            }
            // Every other state must be refused: an EXITED slot is listed reclaimable, so
            // readying an exited thread runs it in a slot the next spawn hands to another.
            if (t->state != ThreadState::BLOCKED)
            {
                return false;
            }
            t->state.to<ThreadState::READY>();
            // The wait edge is what confers this write: the waker owns a parked thread's
            // control block, so the waker is who chooses its owner, and choosing its own core
            // is what makes a wake land where the waker runs.
            uint32_t const me = kickos_kernel_core();
            publish_ready(t, SCHED_HOME_FOR(t, me), me);
            if (t->notify_bound != KOS_NOTIFY_UNBOUND and notify_lend_woken(t))
            {
                watch_lend_settle(held);
            }
            return true;
        }

        [[gnu::hot]]
        void resched_after_wake(Thread* t, Held held)
        {
            KICKOS_ASSERT_EXCLUSION_HELD();
            // Do not switch before start, during exit_current cleanup, or before a parked
            // current's own reschedule: on an inline swap the rest of its span waits for its wake.
            // An equal-priority wake must not rotate an exiting thread away either.
            Thread const* const c = current();
            if (c == nullptr or c->state == ThreadState::EXITED or c->state == ThreadState::BLOCKED
                or (c->dying and t->prio <= c->prio))
            {
#if KICKOS_KERNEL_CORES > 1
                // Declined without a pass, so placed here; an exiting caller's own pass takes
                // it where it lands on this core.
                place_and_ask(t, kickos_kernel_core(), held);
#endif
                return;
            }
            pick_and_seat(t, held);
        }

#if KICKOS_KERNEL_CORES > 1
        void place_ready(Thread* t, Held held)
        {
            KICKOS_ASSERT_EXCLUSION_HELD();
            place_and_ask(t, kickos_kernel_core(), held);
        }
#endif

        [[gnu::hot]]
        void wake(Thread* t, Held held)
        {
            KICKOS_ASSERT_EXCLUSION_HELD();
            if (wake_no_resched(t, held))
            {
                resched_after_wake(t, held);
            }
        }

        [[gnu::hot]]
        void set_prio(Thread* t, uint8_t p, [[maybe_unused]] Held held)
        {
            KICKOS_ASSERT_EXCLUSION_HELD();
            if (t->prio == p)
            {
                return;
            }
#if KICKOS_KERNEL_CORES > 1
            Kernel& k = kernel();
            KernelCore const me = kickos_kernel_core();
            if (not linked_here(t, me))
            {
                t->prio = p;
                ring_reseat(t, me);
                return;
            }
            // A peer's change this core has yet to apply leaves `prio` and the key apart. One undone
            // before that moves nothing, or `t` loses its place among its equals: the request still
            // on its way finds nothing to re-seat, and places a READY `t`.
            uint8_t const old = t->rq_prio;
            if (p == old)
            {
                t->prio = p;
                return;
            }
            bool const lowered = p < t->prio;
            policy_on_remove(t);
            t->prio = p;
            t->rq_prio = p;
            policy_on_ready(t, lowered);
            if (t->state == ThreadState::READY)
            {
                // A caller mid-walk cannot take a pass, so this core owes itself one.
                if (place(t, me, held) == (1u << me))
                {
                    klock_resched_self();
                }
                return;
            }
            // A raise is never a drop. A lowering leaves seated_prio high for the pass that sees
            // it, which the caller takes.
            if (k.current(me) == t and p > old)
            {
                k.seated_prio[me] = p;
            }
#else
            if (t->state == ThreadState::READY or t->state == ThreadState::RUNNING)
            {
                bool const lowered = p < t->prio;
                policy_on_remove(t);
                t->prio = p;
                policy_on_ready(t, lowered);
                return;
            }
            // A BLOCKED thread is on no ready list, and neither queue it can be on is
            // prio-ordered: wq_pop_highest rescans at pop, the timer list is deadline-sorted.
            t->prio = p;
#endif
        }

#if KICKOS_HAVE_ASPACE
        // window_step's unmap, ending the waits on the words it took. noinline: off the donor
        // release's chain.
        __attribute__((noinline)) bool window_pass(Thread const* c, uint16_t holder,
                                                   Domain** lender, uintptr_t* lent, Held lock)
        {
            Domain* const d = thread_domain(c);
            MapPass pass;
            if (not aspace_window_unmap_pass(domain_space(d), domain_ranges_mut(d), holder, &pass,
                                             lender, lent))
            {
                return false;
            }
            word_reach_lost(domain_space(d), pass.base, pass.bytes, lock);
            return true;
        }

        // One locked pass of a dying thread's window unmap, the shootdown included, then of the
        // frame map it held in flight: false once `c` holds neither. Its caller opens the window
        // between passes, so this frame and the donor release are on neither's chain.
        __attribute__((noinline)) bool window_step(Thread const* c)
        {
            uint16_t const holder = static_cast<uint16_t>(kernel().threads.index_of(c) + 1);
            IrqLock lock;
            Domain* lender = nullptr;
            uintptr_t lent = 0;
            if (not window_pass(c, holder, &lender, &lent, lock))
            {
                return presync_map_unwind_pass(lock);
            }
            if (lender != nullptr)
            {
                domain_unlend(lender, lent);
                domain_release(lender);
            }
            return true;
        }

        // One locked pass trimming what `c`'s space maps of runs a caller sized, once no thread of
        // its task can reach the space again: the release that ends the space is left the image
        // and the stacks. False once none is left. Its caller opens the window, as
        // window_step's does.
        __attribute__((noinline)) bool trim_step(Thread const* c)
        {
            IrqLock lock;
            Domain* const d = task_domain(c->task);
            return task_sheds(c->task)
                   and aspace_trim_pass(domain_space(d), domain_ranges_mut(d));
        }

#endif

        // What a dying thread gives back of its space and its devices once its windows are gone.
        // Inlined: a frame here deepens the exit stubs' teardown chain.
        inline __attribute__((always_inline)) void leave_locked(Thread* c, Held lock)
        {
#if KICKOS_HAVE_ASPACE
            // Release the user stack before task_release can destroy its space.
            // Execution is on the kernel stack; no later code may touch the user stack.
            if (c->kstack_owned)
            {
                word_reach_lost(domain_space(thread_domain(c)),
                                reinterpret_cast<uintptr_t>(c->stack_base), c->stack_size,
                                lock);
                ustack_free(thread_domain(c),
                            reinterpret_cast<uintptr_t>(c->stack_base), c->stack_size);
                c->stack_base = nullptr;
                c->stack_size = 0;
                // The reclaim-point harvest reads this flag to push an arena block onto
                // the free list.
                c->kstack_owned = false;
            }
#if KICKOS_KERNEL_CORES > 1
            c->left_space = true;
            aspace_install_boot();
#endif
#endif
            // After the unmaps above, which ended the waits on words leaving with this
            // thread: only words that stay are handed over.
            mutex_owner_exit(c, lock);
            // Release the device windows before teardown can wake a supervisor into a
            // respawn that asks for them. No return to user code follows. Each block is
            // re-gated while its window is still held, so no second holder is admitted first.
            for (arch_mpu_region const& r : c->mpu)
            {
                if ((r.attr & ARCH_MPU_DEV) != 0)
                {
                    // -KOS_ENOSYS and -KOS_EINVAL are the answers for a block nothing gates.
                    (void)arch_periph_disable(r.base);
                }
            }
            c->mpu.drop_devices();
#if KICKOS_ARCH_HAS_PORTS
            // Its ports too: the next switch on this core closes them.
            c->ctx.port_count = 0;
            c->ctx.port_places = 0;
#endif
        }

        // The dying thread leaves its task. Inlined as leave_locked.
        inline __attribute__((always_inline)) void release_locked(Thread* c, int slot,
                                                                  Task** left_task,
                                                                  uint16_t* left_gen,
                                                                  bool* emptied_task, Held lock)
        {
            // Capture task identity before retiring membership.
            *left_task = c->task;
            *left_gen = task_gen(c->task);
            *emptied_task = task_release(c->task, lock);
            // Clear the task pointer if this death empties the group, since its slot
            // may be freed during teardown gaps. With surviving siblings, retain it
            // until teardown finishes so still-open capabilities remain in the task budget.
            if (*emptied_task)
            {
                task_member_leave(c, slot);
            }
        }

        // One locked pass ending a task `c` created: false once `c` holds none. Its caller opens
        // the window between passes, as window_step's does.
        __attribute__((noinline)) bool created_step(Thread const* c)
        {
            IrqLock lock;
            return task_end_created_by(kernel().threads.kill_tag_of(c), lock);
        }

        void exit_current(int code, ExitCause cause, IrqLock* held)
        {
            Thread* c = nullptr;
            // Save the task pointer across preemptible teardown. Identity remains valid
            // because task_resolve rejects slots without a creator.
            Task* left_task = nullptr;
            uint16_t left_gen = 0;
            bool emptied_task = false;
            int slot = -1;
            bool split = false;
            {
                IrqLock lock;
                c = kernel().current(kickos_kernel_core());
                slot = kernel().threads.index_of(c);
#if KICKOS_KERNEL_STACKS
                // Check the stack canary only after the thread has finished; do not print here,
                // since this exit path sets the minimum stack size.
                int const kslot = kernel().threads.index_of(c);
                if (kslot >= 0 and not kstack_canary_intact(kslot))
                {
                    kpanic(diag::kKstackOverflow);
                }
#endif
                // Not EXITED yet: EXITED makes the slot reclaimable, and the sweep below runs
                // with interrupts unmasked between chunks. `state` cannot be the dying marker,
                // a switch back in rewrites it to RUNNING.
                c->dying = true;
                c->ipc.left_task = task_handle(c->task);
                c->ipc.exit_status = code;
                bool const cancelled = c->cancel_kind != CANCEL_NONE and c->slain_by_fault == 0;
                if (cancelled)
                {
                    c->ipc.exit_status = KOS_EXIT_CANCELLED;
                }
                // Before the sweep, not inside it: cap_teardown drops and retakes IrqLock
                // every KCAP_TEARDOWN_CHUNK slots, and a notification still naming this thread
                // across one of those gaps is a wake into a thread already in teardown.
                // Unconsumed bits are left pending for the next server.
                notify_unbind_self(c, lock);
                // It hands the console to nobody any more.
                (void)console_handover_undo(c);
                // A fault or a task-scope exit ends the group (task_end), and so does the entry's
                // death by any cause. A cancelled entry latches nothing: the task keeps
                // KOS_EXIT_CANCELLED. An essential thread's death latches a fault, which a task
                // already ended keeps out.
                bool const ends_with =
                    cause == EXIT_FAULTED or cause == EXIT_TASK or c->task_role == TASK_ROLE_ENTRY;
                Task* ending = nullptr;
                if (ends_with or c->task_role == TASK_ROLE_ESSENTIAL)
                {
                    ending = c->task;
                }
                // Ahead of the task's end, whose wakes can run a watcher that prints, or ends the
                // system, before this thread runs again.
                if (c->console_kept != 0)
                {
                    krecord_end(ending);
                }
                if (ends_with)
                {
                    // A driver that ends its task by itself has written what it was handed; one
                    // slain or faulting may not have. Ahead of the end, which reclaims the console.
                    if (cause != EXIT_FAULTED and c->cancel_kind == CANCEL_NONE and task_serves_console(ending))
                    {
                        console_held_written();
                    }
                    task_end(ending, code, not cancelled, lock);
                }
                else if (ending != nullptr)
                {
                    task_end(ending, KOS_EXIT_FAULT, true, lock);
                }
                if (kernel().threads.is_root(c) and c->task != nullptr)
                {
                    kernel().init_status = c->task->exit_status;
                }
#if KICKOS_HAVE_ASPACE
                // A thread leaving inside a call's work outside the lock: the run it staged and
                // the thread it built have no other owner.
                task_abandon_building(lock);
                presync_exit();
                // Its windows and an ended task's space go in passes outside this bracket.
                uint16_t const holder = static_cast<uint16_t>(slot + 1);
                split = aspace_window_held(domain_ranges(thread_domain(c)), holder)
                        or task_ended(c->task) or presync_record()->map_into != nullptr
                        or presync_record()->table_count != 0;
#endif
                if (not split)
                {
                    leave_locked(c, lock);
                    release_locked(c, slot, &left_task, &left_gen, &emptied_task, lock);
                }
            }
            // Ended only past `dying`, so a cancel read under the caller's bracket reaches the
            // mark with the exclusion never lapsing.
            if (held != nullptr)
            {
                held->end();
            }
#if KICKOS_HAVE_ASPACE
            if (split)
            {
                // Before the device release: a sibling keeps the space and must not keep the
                // mapping.
                while (window_step(c))
                {
#if KICKOS_ARCH_IRQ_WINDOW
                    arch_irq_window();
#endif
                }
                {
                    IrqLock lock;
                    leave_locked(c, lock);
                }
                while (trim_step(c))
                {
#if KICKOS_ARCH_IRQ_WINDOW
                    arch_irq_window();
#endif
                }
                {
                    IrqLock lock;
                    release_locked(c, slot, &left_task, &left_gen, &emptied_task, lock);
                }
            }
#endif
            // The tasks a thread created end with it, before its own task can be reported dead. It
            // creates nothing more.
            while (created_step(c))
            {
#if KICKOS_ARCH_IRQ_WINDOW
                arch_irq_window();
#endif
            }
            // Must close every cap the exiting thread holds before its slot is reclaimable,
            // else object references leak (destroy-on-last-close).
            cap_teardown(c, left_task);
            {
                IrqLock lock;
                // The sweep is done, so no capability of this thread is seated any more and
                // the name has nothing left to account for. Retiring it here rather than
                // above is what keeps a sibling bounded across the sweep.
                Kernel& k = kernel();
                // The emptied run goes back with its CAP_SLOTS charge, so a spawn this lock
                // admits next finds every chunk its task's budget backs.
                task_run_leave(left_task, slot);
                thread_cap_release(c);
                task_member_leave(c, slot);
                // Keep the kernel lock from publishing EXITED until the switch saves this frame.
                k.threads.retire(c);
                // Retry deferred console reclaim after device holders exit and concurrent
                // sweeps complete.
                if (not cap_teardown_active())
                {
                    console_on_driver_death();
                }
                policy_on_remove(c);
                if (c != k.idle(kickos_kernel_core()) and k.live > 0)
                {
                    k.live--;
                }
                // By the last member to finish its sweep, so a watch it raises and a restart the
                // report prompts find everything the task's threads held already free.
                bool const task_dead = task_sweep_done(left_task);
                // EXITED suppresses switching while this loop scans ThreadPool for joiners.
                for (int s = 0; s < k.threads.next; s++)
                {
                    Thread* const w = &k.threads.slots()[s];
                    if (w->wait_join_target() == c)
                    {
                        // The joiner runs once this slot may be another thread's.
                        w->ipc.exit_status = c->ipc.exit_status;
                        thread_abort_park(w, 0, lock);
                    }
                }
                if (task_dead)
                {
                    task_report_death(left_task, left_gen, lock);
                }
                if (k.live == 0)
                {
                    // The init's end is what ended the others.
                    if (k.threads.slots()[ThreadPool::ROOT_INDEX].dying)
                    {
                        code = k.init_status;
                    }
                    kickos_terminate(code);
                }
                reschedule(nullptr, lock);
            }
            // Not unreachable: where the switch is deferred it fires as `lock` is destroyed,
            // so control reaches here with the switch merely pending.
            while (true)
            {
                arch_idle_wait();
            }
        }

        [[gnu::hot]]
        Thread* current()
        {
#if defined(KICKOS_ARCH_CURRENT_ONE_READ)
            return static_cast<Thread*>(arch_current_load());
#elif KICKOS_KERNEL_CORES > 1
            // The core index and its cell are two reads, and a preemptible caller moved to
            // another core between them reads that core's thread.
            arch_irq_state_t const s = arch_irq_save();
            Thread* const t = kernel().current(kickos_kernel_core());
            arch_irq_restore(s);
            return t;
#else
            return kernel().current(kickos_kernel_core());
#endif
        }
        [[gnu::hot]]
        uint64_t next_timed_event()
        {
            return policy_next_timed_event();
        }

        void tick_rr(uint64_t now, Held held)
        {
            KICKOS_ASSERT_EXCLUSION_HELD();
            Thread* c = current();
            if (c == nullptr)
            {
                return;
            }
            if (now < policy_next_timed_event())
            {
                return;
            }
            policy_on_slice_expire(c, now);
            reschedule(nullptr, held);
        }

    }
}

#if KICKOS_KERNEL_CORES > 1
// Runs in the doorbell's interrupt, so the switch this books is performed at the exception
// exit. A core still in bring-up reaches this before its scheduler exists.
extern "C" void kickos_kernel_core_resched_if_owed(void)
{
    if (not ::kickos::klock_resched_take())
    {
        return;
    }
    // The doorbell handler masks interrupts but still needs IrqLock on SMP.
    ::kickos::IrqLock lock;
    ::kickos::KernelCore const me = kickos_kernel_core();
    if (::kickos::kernel().current(me) == nullptr)
    {
        return;
    }
    if (::kickos::irq_retire_serve(lock))
    {
        ::kickos::start_watch_poke();
    }
    // The drain lives here and nowhere a pass can be mid-walk, and what it leaves is owed to
    // this core's next dispatch.
    bool const over = ::kickos::ring_drain(me, ::kickos::SCHED_DRAIN_BUDGET, true, lock);
    if (over)
    {
        ::kickos::klock_resched_self();
    }
    // A drop ask always carries a raise to its holder, so the dispatch that raise enters is
    // where it is answered, and no ordinary pass reads the drop cells.
    ::kickos::push_take(me, lock);
    ::kickos::sched::reschedule(nullptr, lock);
    // A peer that moved a deadline earlier on this core's queue asked for this dispatch, and a
    // pass that switches nothing arms nothing.
    ::kickos::ktime_rearm(::kickos::sched::current(), lock);
#if not KICKOS_ARCH_SWITCH_LANDS_LATER
    ::kickos::ktime_land(lock);
#endif
}
#endif

// Reached only through a context arch_ctx_redirect rebuilt, so `current` is the slain thread
// and this runs privileged at the top of its own stack.
extern "C" void kickos_thread_slay_exit(void* arg)
{
    (void)arg;
#if KICKOS_KERNEL_STACKS
    // The stub completes the death on any stack, so this is the only witness that it runs
    // where a domain sibling cannot rewrite its frames.
    KICKOS_ASSERT(::kickos::sched::current()->ctx.kernel_sp == 0
                  or kickos_fault_frame_on_kernel_stack(__builtin_stack_address(), 0));
#endif
    ::kickos::kconsole_slain();
    if (::kickos::sched::current()->fault_deferred != 0)
    {
        kickos_thread_fault_exit();
    }
    ::kickos::fault_contained_print(::kickos::sched::current());
    int status = KOS_EXIT_CANCELLED;
    if (::kickos::sched::current()->slain_by_fault != 0)
    {
        status = KOS_EXIT_FAULT;
    }
    ::kickos::sched::exit_current(status, ::kickos::sched::EXIT_RETURN);
}
