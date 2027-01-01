// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The GoogleTest layer over the K-seam fixture, separate from kfixture.h for the link
// reason stated there.

#ifndef KICKOS_TESTS_UNIT_KFIXTURE_KSEAM_TEST_H
#define KICKOS_TESTS_UNIT_KFIXTURE_KSEAM_TEST_H

#include <array>
#include <string>

#include <gtest/gtest.h>

#include "kfixture.h"

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/klock.h>
#include <kickos/sched.h>
#include <kickos/task.h>
#include <kickos/thread.h>

namespace kickos
{
    namespace testfix
    {
        // `t` started as the published console's task; null for none serving it.
        inline void console_serve(Task* t, Held held)
        {
            task_console_serve(t);
            if (t != nullptr)
            {
                Thread* top = cap_console_taken(held);
                Thread* const taken = cap_console_serve(held);
                if (taken != nullptr)
                {
                    sched::keep_top(taken, &top, held);
                }
                if (top != nullptr)
                {
                    sched::resched_after_wake(top, held);
                }
            }
        }

        template <class Pool>
        int live_slots(Pool const& pool)
        {
            int n = 0;
            for (int i = 0; i < pool.count(); i++)
            {
                if (pool.live_index(pool.handle_for(i)) >= 0)
                {
                    n++;
                }
            }
            return n;
        }

        // The live slots of the notification, endpoint and IRQ binding pools. Unlike a budget, they
        // count an object that no capability names any more.
        inline std::array<int, 3> live_objects()
        {
            Kernel& k = kernel();
            return {live_slots(k.notifies), live_slots(k.endpoints), live_slots(k.irq_bindings)};
        }

        // A gate derives its own named subclass, because TEST_F takes the fixture CLASS name as
        // the ctest suite name.
        class KSeam : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                reset();
            }
        };
    }
}

// `msg` is a diag:: catalogue entry, never a sentence.
#define KICKOS_EXPECT_PANIC(stmt, msg)                                                            \
    EXPECT_DEATH(                                                                                 \
        {                                                                                         \
            ::kickos::testfix::fold_stdout_into_stderr();                                          \
            stmt;                                                                                 \
        },                                                                                        \
        std::string("KERNEL PANIC: ") + (msg))

// The other way an arm ends: a fixture self-diagnostic, which exits rather than returning a
// state no assertion could interpret. `msg` is a substring of the refusal, so one naming a
// thread id can still be matched.
#define KICKOS_EXPECT_FIXTURE_REFUSAL(stmt, msg)                                                  \
    EXPECT_DEATH(                                                                                 \
        {                                                                                         \
            ::kickos::testfix::fold_stdout_into_stderr();                                          \
            stmt;                                                                                 \
        },                                                                                        \
        std::string("FIXTURE FAIL: ") + (msg))

#if KICKOS_KERNEL_CORES > 1
namespace kickos
{
    namespace testfix
    {
        // Seat a thread as a core's running one, the way the scheduler would. A per-core ready
        // structure makes `current[c]` and `queue_core` one fact, and no real path can separate
        // them: a core only ever picks out of its own queue. A hand seat that writes `current`
        // alone leaves the thread linked into the core that published it, and that core's own
        // scan then meets a thread a peer is running.
        //
        // The membership test is not a link test: a sole member has both links null, exactly as
        // a detached node does, so only the list's own head separates them; unlink refuses a
        // node it does not hold and push_back refuses one that is still linked.
        inline void seat_running_on(Thread* t, uint32_t core)
        {
            Kernel& k = kernel();
            (void)unstage(t);
            // Searched and not indexed: a list is named by the owner and the priority, and a
            // fixture that set either after queueing would have this look in the wrong one,
            // find nothing, and append a node that is still linked somewhere else. The scan
            // costs a fixture nothing and cannot be wrong.
            for (uint32_t c = 0; c < KICKOS_KERNEL_CORES; c++)
            {
                for (uint32_t p = 0; p < KICKOS_NUM_PRIO; p++)
                {
                    List& from = k.ready[c][p];
                    bool found = false;
                    for (ListNode const* n = from.head; n != nullptr; n = n->next)
                    {
                        if (n == &t->link)
                        {
                            found = true;
                            break;
                        }
                    }
                    if (not found)
                    {
                        continue;
                    }
                    from.unlink(&t->link);
                    if (from.empty())
                    {
                        k.ready_bitmap[c] &= ~(1u << p);
                    }
                }
            }
            t->queue_core = static_cast<uint8_t>(core);
            t->rq_prio = t->prio;
            k.ready[core][t->prio].push_back(&t->link);
            k.ready_bitmap[core] |= (1u << t->prio);
            // A thread this seat displaces is still on the core's queue, which is what a switch
            // leaves behind it.
            Thread* const was = k.current(core_at(core));
            if (was != nullptr and was != t and was->state == ThreadState::RUNNING)
            {
                was->state.to<ThreadState::READY>();
            }
            t->state.to<ThreadState::RUNNING>();
            k.current(core_at(core)) = t;
            k.on_cpu[core_at(core)] = t;
            // What the core's last pass seated, or a later pass seating lower sees no drop.
            k.seated_prio[core] = t->prio;
            // Started, as its own first seat would publish it.
            k.sched_out[core].level.store(
                static_cast<uint8_t>(32 - __builtin_clz(k.ready_bitmap[core])));
        }

        // Whether `asker` has a drop ask standing against `holder` that the holder has not
        // answered.
        inline bool drop_asked(uint32_t asker, uint32_t holder)
        {
            Kernel& k = kernel();
            return k.sched_out[asker].drop_asked[holder].load()
                   != k.sched_in[holder].drop_took[asker].load();
        }

        // The ask cell is keyed by target and read from the target's seat, so a read about a
        // peer speaks as that peer for its length.
        inline int owed_at(uint32_t core)
        {
            uint32_t const was = g_core;
            g_core = core;
            int const owed = kickos_kernel_core_resched_owed();
            g_core = was;
            return owed;
        }

        // klock.cc's sequence rows outlive reset(), so an arm starts from what it drains here.
        inline void drain(uint32_t core)
        {
            uint32_t const was = g_core;
            g_core = core;
            (void)klock_resched_take();
            g_core = was;
        }

        // One doorbell dispatch on `core`, in the vector's own order: consume the ask, then enter
        // the scheduler, whose entry drains what was handed to that core before its pass.
        inline void dispatch_as(uint32_t core)
        {
            uint32_t const was = g_core;
            g_core = core;
            kickos_kernel_core_resched_if_owed();
            g_core = was;
        }

        // An idle for `core`, in fixture storage, where no pool scan finds it: pick_next falls back
        // on idle[core] unconditionally, and the fixture seats the boot core's alone.
        inline Thread* seat_idle_on(int slot, uint32_t core)
        {
            Thread* const t = &g_fx.t[slot];
            t->base_prio = KICKOS_PRIO_IDLE;
            t->prio = KICKOS_PRIO_IDLE;
            t->id = static_cast<uint16_t>(slot + 1);
            sched::add_idle(t, core_at(core));
            return t;
        }

        // The calls below run as `core`, which holds for the whole lock span: klock keeps a row
        // per core, and a release as another core leaves the depth of one that never took it.
        inline void pass_as(uint32_t core)
        {
            uint32_t const was = g_core;
            g_core = core;
            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }
            g_core = was;
        }

        inline void wake_as(uint32_t core, Thread* t)
        {
            uint32_t const was = g_core;
            g_core = core;
            {
                IrqLock lock;
                sched::wake(t, lock);
            }
            g_core = was;
        }

        inline void set_prio_as(uint32_t core, Thread* t, uint8_t p)
        {
            uint32_t const was = g_core;
            g_core = core;
            {
                IrqLock lock;
                sched::set_prio(t, p, lock);
            }
            g_core = was;
        }

        inline void set_affinity_as(uint32_t core, Thread* t, uint32_t mask)
        {
            uint32_t const was = g_core;
            g_core = core;
            sched::set_affinity(t, mask);
            g_core = was;
        }

        inline void slay_as(uint32_t core, Thread* t)
        {
            uint32_t const was = g_core;
            g_core = core;
            {
                IrqLock lock;
                thread_cancel_kind(t, CANCEL_SLAY, lock);
            }
            g_core = was;
        }

        inline bool linked_on(Thread const* t, uint32_t core)
        {
            for (ListNode const* n = kernel().ready[core][t->prio].head; n != nullptr; n = n->next)
            {
                if (n == &t->link)
                {
                    return true;
                }
            }
            return false;
        }

        // Entries written toward `to` and not yet drained, the unpublished ones included.
        inline uint32_t in_flight(uint32_t from, uint32_t to)
        {
            return kernel().sched_out[from].staged[to] - kernel().sched_in[to].tail[from].load();
        }
    }
}
#endif

#endif
