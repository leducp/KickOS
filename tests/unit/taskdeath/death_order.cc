// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One thread of a family of tasks is killed in every gap of another's exit, each pair in turn, after
// each choice of the others has left: the watched task's death is reported once, when nothing below it
// is left, no record goes back under a thread that still sweeps, and every record, hold and domain
// reference is back at the end.

#include <kickos/domain.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
#include <kickos/task.h>

#include "kseam_test.h"

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            // The watched task's entry and a sibling, the entry of a task it owns, that of one which
            // that one owns, and the supervisor that owns the watched task.
            enum Who
            {
                ENTRY = 0,
                SIBLING,
                CHILD,
                GRANDCHILD,
                SUPERVISOR,
                WHO_COUNT
            };
            constexpr int SLOT_BYSTANDER = WHO_COUNT;
            constexpr uint8_t PRIO = 5;
            // Past the widest table one chunk holds, so a sweep opens gaps of its own.
            constexpr uint32_t WIDTH = KICKOS_SEAM_ROOT_WIDTH;
            static_assert(WIDTH > 2 * KCAP_TEARDOWN_CHUNK, "an exit's sweep must span three chunks");

            struct Family
            {
                Thread* thread[WHO_COUNT] = {};
                Task* watched = nullptr;
                Task* below[2] = {};
                Domain* domain[3] = {};
                kos_task_t handle = KOS_TASK_NONE;
                kos_task_t below_handle[2] = {};
                int note = 0;
                int raised = 0;
                int inner = 0;
                bool fired = false;
            };
            Family g_f;

            bool gone(Who w)
            {
                return g_f.thread[w]->state == ThreadState::EXITED;
            }

            // What the supervisor can see now, and the raise it has not counted yet.
            void look()
            {
                bool const over = gone(ENTRY) and gone(SIBLING) and gone(CHILD) and gone(GRANDCHILD);
                if (not gone(CHILD) or not gone(GRANDCHILD))
                {
                    EXPECT_EQ(task_handle(g_f.below[0]), g_f.below_handle[0]);
                }
                if (not gone(GRANDCHILD))
                {
                    EXPECT_EQ(task_handle(g_f.below[1]), g_f.below_handle[1]);
                }
                if (g_f.thread[SUPERVISOR]->dying)
                {
                    return; // it lets go of the watched one, and nobody is left to tell
                }
                Notification* const n = kernel().notifies.resolve(g_f.note);
                if (n->pending != 0)
                {
                    g_f.raised++;
                    n->pending = 0;
                }
                EXPECT_EQ(task_resolve(g_f.handle), g_f.watched);
                EXPECT_EQ((g_f.watched->marks & KOS_TASK_DEAD) != 0, over);
                EXPECT_EQ(g_f.raised, static_cast<int>(over));
            }

            Task* owned_by(Thread* owner, Who w)
            {
                int err = 0;
                Task* made = nullptr;
                {
                    IrqLock lock;
                    made = task_held(owner, &err, lock);
                }
                g_f.thread[w] = seat_pool(w, PRIO);
                join_task(g_f.thread[w], made);
                g_f.thread[w]->task_role = TASK_ROLE_ENTRY;
                attach_caps(g_f.thread[w], WIDTH);
                return made;
            }

            void family()
            {
                g_f = Family{};
                (void)seat_pool(SLOT_BYSTANDER, PRIO);
                g_f.thread[SUPERVISOR] = seat_pool(SUPERVISOR, PRIO);
                g_f.watched = owned_by(g_f.thread[SUPERVISOR], ENTRY);
                g_f.thread[SUPERVISOR]->task_role = TASK_ROLE_ENTRY;
                g_f.thread[SIBLING] = seat_pool(SIBLING, PRIO);
                join_task(g_f.thread[SIBLING], g_f.watched);
                g_f.below[0] = owned_by(g_f.thread[ENTRY], CHILD);
                g_f.below[1] = owned_by(g_f.thread[CHILD], GRANDCHILD);
                g_f.domain[0] = task_domain(g_f.watched);
                g_f.domain[1] = task_domain(g_f.below[0]);
                g_f.domain[2] = task_domain(g_f.below[1]);
                g_f.handle = task_handle(g_f.watched);
                g_f.below_handle[0] = task_handle(g_f.below[0]);
                g_f.below_handle[1] = task_handle(g_f.below[1]);
                IrqLock lock;
                (void)notification_for(g_f.thread[SUPERVISOR]->task, &g_f.note);
                task_watch_arm(g_f.watched, g_f.note, 0u, KOS_TASK_DEAD, lock);
            }

            void inner_dies()
            {
                g_f.fired = true;
                run_exit_in_gap(g_f.thread[g_f.inner], 0);
                look();
            }

            class DeathOrder : public KSeam, public ::testing::WithParamInterface<std::tuple<int, int>>
            {
              protected:
                static void exits(int w)
                {
                    kernel().current(kickos_kernel_core()) = g_f.thread[w];
                    run_exit(0);
                }

                // `outer` leaves with `inner` killed in its gap `at`, after the threads `before`
                // names, by bit, then every other one leaves: whether `outer` opened that gap.
                static bool dies_in_gap(Who outer, Who inner, uint32_t before, uint32_t at)
                {
                    reset();
                    uint32_t const holds = kernel().task_holds;
                    family();
                    g_f.inner = inner;
                    for (int w = 0; w < WHO_COUNT; w++)
                    {
                        if (((before >> w) & 1u) != 0u)
                        {
                            exits(w);
                            look();
                        }
                    }
                    run_in_chunk_gap(inner_dies, at);
                    exits(outer);
                    bool const fired = g_f.fired;
                    run_in_chunk_gap(nullptr, 0);
                    look();
                    bool const all = gone(SUPERVISOR) or inner == SUPERVISOR;
                    for (int w = 0; w < WHO_COUNT; w++)
                    {
                        if (not gone(static_cast<Who>(w)) and (all or w != SUPERVISOR))
                        {
                            exits(w);
                            look();
                        }
                    }
                    for (Task const* const t : g_f.below)
                    {
                        EXPECT_EQ(t->owner, 0u);
                        EXPECT_EQ(t->refcount, 0u);
                        EXPECT_EQ(t->sweeping, 0u);
                    }
                    for (Domain const* const d : g_f.domain)
                    {
                        EXPECT_EQ(d->refcount, 0u);
                    }
                    if (all)
                    {
                        EXPECT_EQ(task_resolve(g_f.handle), nullptr);
                    }
                    // The supervisor's own, which the fixture's init owns, and the watched one it
                    // holds.
                    EXPECT_EQ(kernel().task_holds, holds + 1u + static_cast<uint32_t>(not all));
#if KICKOS_KERNEL_CORES > 1
                    EXPECT_EQ(g_exit_window_opened, 0u) << "a thread reported gone was still on its stack";
#endif
                    return fired;
                }
            };
        }

        TEST_P(DeathOrder, a_kill_in_any_gap_of_an_exit_reports_one_death_and_leaves_nothing)
        {
            Who const outer = static_cast<Who>(std::get<0>(GetParam()));
            Who const inner = static_cast<Who>(std::get<1>(GetParam()));
            uint32_t const pair = (1u << outer) | (1u << inner);
            for (uint32_t before = 0; outer != inner and before < (1u << WHO_COUNT); before++)
            {
                if ((before & pair) != 0u)
                {
                    continue;
                }
                uint32_t at = 1;
                while (dies_in_gap(outer, inner, before, at))
                {
                    ASSERT_FALSE(HasFailure()) << "gap " << at << " after " << before;
                    at++;
                }
                EXPECT_GT(at, 5u) << "fixture: an exit opens a gap between its steps";
            }
        }

        INSTANTIATE_TEST_SUITE_P(Pairs, DeathOrder,
                                 ::testing::Combine(::testing::Range(0, static_cast<int>(WHO_COUNT)),
                                                    ::testing::Range(0, static_cast<int>(WHO_COUNT))));
    }
}
