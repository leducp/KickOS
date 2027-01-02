// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A waiter on a watch of a task's death lends its priority to that task's threads, over the real
// task.cc, sync.cc and sched.cc: a thread it lifts above the one that runs takes the core, though
// nothing was woken.

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>

#include "kseam_test.h"
#include "sched_case.h"

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            constexpr uint8_t PRIO_WATCHED = 4;
            constexpr uint8_t PRIO_RUNNING = 6;
            constexpr uint8_t PRIO_WAITER = 14;
            constexpr uint32_t BIT = 3;

            class SysWatchLoan : public KSeam
            {
              protected:
                // A member of `watched_` is ready below the thread that runs, and a third thread
                // waits for the bit a watch of that task raises.
                void SetUp() override
                {
                    KSeam::SetUp();
                    (void)seat_pool(0, KICKOS_PRIO_MIN); // the system ends with its last thread
                    group_ = task(0);
                    watched_ = task(1);
                    runs_ = seat_pool(1, PRIO_RUNNING);
                    join_task(runs_, group_);
                    pass();
                    member_ = seat_pool(2, PRIO_WATCHED);
                    join_task(member_, watched_);
                    waiter_ = seat_pool(3, PRIO_WAITER);
                    join_task(waiter_, group_);
                    IrqLock lock;
                    park_on_notification(waiter_, notification_for(group_, &note_), 1u << BIT);
                    ASSERT_EQ(running(), runs_) << "fixture: the member is ready below it";
                }

                void arm()
                {
                    watch_ = watch_for(runs_, watched_, note_, BIT, KOS_TASK_DEAD);
                }

                void end()
                {
                    IrqLock lock;
                    task_stop(watched_, lock);
                }

                Task* group_ = nullptr;
                Task* watched_ = nullptr;
                Thread* runs_ = nullptr;
                Thread* member_ = nullptr;
                Thread* waiter_ = nullptr;
                int note_ = 0;
                uint32_t watch_ = KCAP_INVALID;
            };
        }

        TEST_F(SysWatchLoan, a_watch_armed_on_an_ended_task_runs_the_thread_it_lifts)
        {
            end();
            ASSERT_EQ(running(), runs_) << "fixture: the end alone lifts nobody";

            arm();

            EXPECT_EQ(member_->prio, PRIO_WAITER);
            EXPECT_EQ(running(), member_) << "the lifted thread waits for an unrelated pass";
            EXPECT_EQ(waiter_->state, ThreadState::BLOCKED);
        }

        TEST_F(SysWatchLoan, the_end_of_a_watched_task_runs_the_thread_it_lifts)
        {
            arm();
            ASSERT_EQ(member_->prio, PRIO_WATCHED) << "fixture: a live task is lent nothing";

            end();

            EXPECT_EQ(member_->prio, PRIO_WAITER);
            EXPECT_EQ(running(), member_) << "the lifted thread waits for an unrelated pass";
            EXPECT_EQ(waiter_->state, ThreadState::BLOCKED);
        }

        // The watched task's own thread is gone: a child of it and that one's child are what the
        // waiter waits for.
        class SysWatchLoanDown : public SysWatchLoan
        {
          protected:
            void SetUp() override
            {
                SysWatchLoan::SetUp();
                int err = 0;
                member_->task_role = TASK_ROLE_ENTRY;
                Thread* above = member_;
                for (int i = 0; i < 2; i++)
                {
                    Task* below = nullptr;
                    {
                        IrqLock lock;
                        below = task_held(above, &err, lock);
                    }
                    ASSERT_NE(below, nullptr);
                    below_[i] = seat_pool(4 + i, PRIO_WATCHED);
                    join_task(below_[i], below);
                    below_[i]->task_role = TASK_ROLE_ENTRY;
                    above = below_[i];
                }
            }

            static void exits(Thread* t)
            {
                kernel().current(kickos_kernel_core()) = t;
                run_exit(0);
            }

            Thread* below_[2] = {};
        };

        TEST_F(SysWatchLoanDown, a_waiter_lends_to_each_task_below_as_it_ends)
        {
            arm();
            exits(member_);
            EXPECT_EQ(below_[0]->prio, PRIO_WAITER) << "the child the death waits for runs at its own priority";
            EXPECT_EQ(below_[1]->prio, PRIO_WATCHED) << "a live task is lent nothing";

            exits(below_[0]);
            EXPECT_EQ(below_[1]->prio, PRIO_WAITER) << "the last grandchild is lent nothing";
            EXPECT_EQ(waiter_->state, ThreadState::BLOCKED);

            exits(below_[1]);
            EXPECT_NE(waiter_->state, ThreadState::BLOCKED) << "the death was not reported";
        }

        TEST_F(SysWatchLoanDown, a_watch_armed_or_closed_late_reaches_the_last_grandchild)
        {
            exits(member_);
            exits(below_[0]);
            ASSERT_EQ(below_[1]->prio, PRIO_WATCHED) << "fixture: lent to before the watch";

            arm();
            EXPECT_EQ(below_[1]->prio, PRIO_WAITER);

            {
                IrqLock lock;
                ASSERT_EQ(handle_close(runs_, watch_, lock), 0);
            }
            EXPECT_EQ(below_[1]->prio, PRIO_WATCHED) << "lent to by nobody";
        }

        // A wake does not take the core from a dying thread at or above the woken one. A loan that
        // ends in the same span does.
        TEST_F(SysWatchLoan, a_dying_thread_leaves_the_core_to_a_lifted_one_beside_a_lower_wake)
        {
            runs_->dying = true;
            Thread* const woken = seat_pool(4, PRIO_WATCHED);
            join_task(woken, group_);
            {
                IrqLock lock;
                sched::resched_after_lend(woken, lock);
            }
            ASSERT_EQ(running(), runs_) << "a lower wake alone took the core";
            {
                IrqLock lock;
                sched::set_prio(member_, PRIO_WAITER, lock);
                sched::resched_after_lend(woken, lock);
            }
            EXPECT_EQ(running(), member_);
        }
    }
}
