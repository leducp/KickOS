// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// KOS_SYS_THREAD_JOIN over the REAL kernel/syscall/syscall_thread.cc at the region posture, for a
// target that has already exited: a sibling of its task is told it is gone and how it ended, and a
// thread of another task is told neither, whether it created the target or not.

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "kseam_test.h"
#include "stub_seam.h"

extern "C" uint64_t syscall_dispatch(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2,
                                     uintptr_t a3, uintptr_t a4);

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            constexpr uint8_t PRIO = 10;

            Thread*& running()
            {
                return kernel().current(kickos_kernel_core());
            }

            class SysThreadJoin : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    group_ = task(0);
                    other_ = task(1);
                    joiner_ = seat_pool(1, PRIO);
                    target_ = seat_pool(2, PRIO);
                    stranger_ = seat_pool(3, PRIO);
                    join_task(joiner_, group_);
                    join_task(target_, group_);
                    join_task(stranger_, other_);
                    {
                        IrqLock lock;
                        handle_ = static_cast<kos_thread_t>(
                            kernel().threads.handle_for(kernel().threads.index_of(target_)));
                    }
                }

                void exit_target(int code = 0)
                {
                    kernel().current(kickos_kernel_core()) = target_;
                    run_exit(code);
                    ASSERT_EQ(target_->state, ThreadState::EXITED) << "fixture: the target lives";
                }

                uint64_t join_raw(Thread* caller, uint64_t deadline)
                {
                    kernel().current(kickos_kernel_core()) = caller;
                    return syscall_dispatch(KOS_SYS_THREAD_JOIN, handle_, kos_u64_lo(deadline),
                                            kos_u64_hi(deadline), 0, 0);
                }

                int32_t join_as(Thread* caller, uint64_t deadline)
                {
                    return static_cast<int32_t>(join_raw(caller, deadline));
                }

                // The answer of a join that answers 0 carries the status `want`, twice.
                void expect_status(Thread* caller, int32_t want)
                {
                    uint64_t const answer = kos_u64_join(0u, static_cast<uint32_t>(want));
                    EXPECT_EQ(join_raw(caller, 0u), answer);
                    EXPECT_EQ(join_raw(caller, 0u), answer) << "the second join";
                }

                int32_t cancel_as(Thread* caller)
                {
                    kernel().current(kickos_kernel_core()) = caller;
                    return static_cast<int32_t>(
                        syscall_dispatch(KOS_SYS_THREAD_CANCEL, handle_, KOS_CANCEL_KILL, 0, 0, 0));
                }

                Task* group_ = nullptr;
                Task* other_ = nullptr;
                Thread* joiner_ = nullptr;
                Thread* target_ = nullptr;
                Thread* stranger_ = nullptr;
                kos_thread_t handle_ = KOS_THREAD_NONE;
            };
        }

        TEST_F(SysThreadJoin, a_sibling_joining_an_exited_thread_it_did_not_create_is_told_it_is_gone)
        {
            exit_target();

            EXPECT_EQ(join_as(joiner_, 0u), 0);
        }

        TEST_F(SysThreadJoin, a_join_answers_the_code_the_thread_exited_with)
        {
            exit_target(5);
            expect_status(joiner_, 5);
        }

        // Any int is a code, one that reads as an error of the join included.
        TEST_F(SysThreadJoin, a_negative_code_is_not_taken_for_a_refusal)
        {
            exit_target(-KOS_EBADF);
            expect_status(joiner_, -KOS_EBADF);
        }

        // As its task's status: a cancelled thread was ended, whatever it did on its way.
        TEST_F(SysThreadJoin, a_cancelled_thread_answers_cancelled_whatever_code_it_gave)
        {
            target_->cancel_kind = CANCEL_KILL;
            exit_target(5);
            expect_status(joiner_, KOS_EXIT_CANCELLED);
        }

        // Handed over at the wake: the joiner runs once the slot may be another thread's.
        TEST_F(SysThreadJoin, a_parked_joiner_is_handed_the_code_at_its_wake)
        {
            park_join(joiner_, target_);
            exit_target(7);
            EXPECT_EQ(joiner_->wait_result, 0);
            EXPECT_EQ(joiner_->ipc.exit_status, 7);
        }

        TEST_F(SysThreadJoin, another_task_s_thread_is_refused_before_the_exit_and_after_it)
        {
            EXPECT_EQ(join_as(stranger_, 0u), -KOS_EPERM) << "a live thread of another task";
            EXPECT_EQ(cancel_as(stranger_), -KOS_EPERM);

            exit_target(5);

            EXPECT_EQ(join_raw(stranger_, 0u), static_cast<uint64_t>(-KOS_EPERM))
                << "an exit code went to another task";
            EXPECT_EQ(cancel_as(stranger_), -KOS_EBADF) << "nothing is left to cancel";
        }

        // Root is the init's entry: its end is its task's, whose other members die with it.
        TEST_F(SysThreadJoin, a_sibling_cancels_the_init_s_first_thread_and_the_init_ends)
        {
            Thread* const root = seat_pool(ThreadPool::ROOT_INDEX, PRIO);
            join_task(root, group_);
            handle_ = kernel().threads.handle_for(ThreadPool::ROOT_INDEX);
            EXPECT_EQ(cancel_as(stranger_), -KOS_EPERM);
            EXPECT_EQ(root->cancel_kind, CANCEL_NONE);

            EXPECT_EQ(cancel_as(joiner_), 0);

            EXPECT_EQ(root->cancel_kind, CANCEL_KILL);
            kernel().current(kickos_kernel_core()) = root;
            run_exit(0);
            ASSERT_EQ(root->state, ThreadState::EXITED) << "fixture: root lives";
            EXPECT_TRUE(task_ended(group_));
            EXPECT_EQ(kernel().init_status, KOS_EXIT_CANCELLED);
            EXPECT_EQ(joiner_->cancel_kind, CANCEL_SLAY) << "a member outlives the init's end";
            EXPECT_EQ(stranger_->cancel_kind, CANCEL_NONE);
        }

        // Its next call ends it, whatever that call is.
        TEST_F(SysThreadJoin, a_thread_that_cancels_itself_runs_on_to_its_next_call)
        {
            EXPECT_EQ(cancel_as(target_), 0);

            EXPECT_EQ(target_->cancel_kind, CANCEL_KILL);
            EXPECT_EQ(running(), target_) << "the call did not return to its caller";
            EXPECT_FALSE(target_->dying);
            run_noreturn([] { (void)syscall_dispatch(KOS_SYS_YIELD, 0, 0, 0, 0, 0); });
            ASSERT_EQ(target_->state, ThreadState::EXITED);
            expect_status(joiner_, KOS_EXIT_CANCELLED);
            EXPECT_FALSE(task_ended(group_)) << "a member's cancel ended its task";
        }

        TEST_F(SysThreadJoin, a_task_s_first_thread_that_cancels_itself_ends_the_task)
        {
            target_->task_role = TASK_ROLE_ENTRY;
            EXPECT_EQ(cancel_as(target_), 0);
            EXPECT_FALSE(task_ended(group_)) << "the task ended ahead of its thread";

            run_noreturn([] { (void)syscall_dispatch(KOS_SYS_YIELD, 0, 0, 0, 0, 0); });

            EXPECT_TRUE(task_ended(group_));
            EXPECT_EQ(group_->exit_status, KOS_EXIT_CANCELLED);
            EXPECT_EQ(joiner_->cancel_kind, CANCEL_SLAY) << "a member outlives its task";
        }

        TEST_F(SysThreadJoin, a_thread_may_not_slay_itself)
        {
            running() = target_;

            EXPECT_EQ(static_cast<int32_t>(syscall_dispatch(KOS_SYS_THREAD_CANCEL, handle_,
                                                            KOS_CANCEL_SLAY, 0, 0, 0)),
                      -KOS_EINVAL);
            EXPECT_EQ(target_->cancel_kind, CANCEL_NONE);
        }

        // The cancel answers once it is raised, the target still alive; the join is what waits.
        TEST_F(SysThreadJoin, a_cancel_raises_and_answers_at_once_and_the_join_reports_the_end)
        {
            EXPECT_EQ(cancel_as(joiner_), 0);

            EXPECT_EQ(target_->cancel_kind, CANCEL_KILL);
            EXPECT_EQ(joiner_->wait_kind, WAIT_NONE) << "the cancel parked its caller";
            EXPECT_NE(target_->state, ThreadState::EXITED) << "the cancel waited for the end";
            EXPECT_EQ(join_as(joiner_, 0u), -KOS_EBUSY) << "a polled join before the end";
            g_now_ns = 1000u;
            EXPECT_EQ(join_as(joiner_, 1000u), -KOS_ETIMEDOUT) << "a passed join before the end";
            exit_target();
            EXPECT_EQ(join_as(joiner_, 0u), 0) << "the join did not report the cancelled end";
        }
    }
}
