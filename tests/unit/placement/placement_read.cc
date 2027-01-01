// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The placement reads, kos_thread_affinity and kos_task_cores, over the real
// kernel/syscall/syscall_thread.cc at two kernel cores: each answers what its setter left, and
// reaches exactly what that setter reaches.

#include <kickos/irqlock.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include "kseam_test.h"
#include "syscall_internal.h"

using namespace kickos;
using namespace kickos::testfix;

namespace
{
    constexpr uint8_t PRIO = 5;
    constexpr uint32_t CORE_ONE = 1u << 1;

    class PlacementRead : public KSeam
    {
      protected:
        void SetUp() override
        {
            KSeam::SetUp();
            mine_ = task(0);
            main_ = seat_pool(1, PRIO);
            join_task(main_, mine_);
            seat_running_on(main_, 0);
            mate_ = seat_pool(2, PRIO);
            join_task(mate_, mine_);
        }

        static kos_thread_t handle(Thread const* t)
        {
            Kernel& k = kernel();
            return k.threads.handle_for(k.threads.index_of(t));
        }

        Task* mine_ = nullptr;
        Thread* main_ = nullptr;
        Thread* mate_ = nullptr;
    };
}

TEST_F(PlacementRead, affinity_reads_what_set_affinity_left)
{
    ASSERT_EQ(thread_affinity_call(handle(mate_), CORE_ONE), static_cast<int>(CORE_ONE));
    EXPECT_EQ(thread_affinity_call(handle(mate_), KOS_AFFINITY_QUERY), static_cast<int>(CORE_ONE))
        << "the read answered another mask than the setter left";
    EXPECT_EQ(thread_affinity_call(handle(main_), KOS_AFFINITY_QUERY),
              static_cast<int>(main_->affinity));
}

TEST_F(PlacementRead, a_zero_request_reads_back_resolved)
{
    ASSERT_EQ(thread_affinity_call(handle(mate_), CORE_ONE), static_cast<int>(CORE_ONE));
    ASSERT_EQ(thread_affinity_call(handle(mate_), 0),
              static_cast<int>(task_default_cores(mine_)));
    EXPECT_EQ(thread_affinity_call(handle(mate_), KOS_AFFINITY_QUERY),
              static_cast<int>(task_default_cores(mine_)));
}

TEST_F(PlacementRead, bit_31_alone_is_the_query_and_never_core_31)
{
    ASSERT_EQ(thread_affinity_call(handle(mate_), CORE_ONE), static_cast<int>(CORE_ONE));
    EXPECT_EQ(thread_affinity_call(handle(mate_), 1u << 31), static_cast<int>(CORE_ONE))
        << "a mask of bit 31 alone did not read the mask";
    EXPECT_EQ(mate_->affinity, CORE_ONE) << "the query set a mask";
}

TEST_F(PlacementRead, another_task_s_thread_is_eperm)
{
    Thread* const stranger = seat_pool(3, PRIO);
    join_task(stranger, task(1));
    EXPECT_EQ(thread_affinity_call(handle(stranger), KOS_AFFINITY_QUERY), -KOS_EPERM)
        << "a caller read another task's placement";
}

TEST_F(PlacementRead, an_exited_thread_is_ebadf)
{
    kos_thread_t const h = handle(mate_);
    *reinterpret_cast<ThreadState*>(&mate_->state) = ThreadState::EXITED;
    EXPECT_EQ(thread_affinity_call(h, KOS_AFFINITY_QUERY), -KOS_EBADF);
    EXPECT_EQ(thread_affinity_call(KOS_THREAD_NONE, KOS_AFFINITY_QUERY), -KOS_EBADF);
}

TEST_F(PlacementRead, task_self_names_the_caller_s_task)
{
    {
        IrqLock lock;
        mine_->core_set = CORE_ONE;
    }
    EXPECT_EQ(task_cores(KOS_TASK_SELF), static_cast<int>(CORE_ONE))
        << "KOS_TASK_SELF read another task's grant";
}

TEST_F(PlacementRead, a_task_the_caller_did_not_create_is_eperm)
{
    Task* const theirs = task(1);
    join_task(seat_pool(3, PRIO), theirs);
    EXPECT_EQ(task_cores(task_handle(theirs)), -KOS_EPERM)
        << "the caller read a grant it did not create";
    int err = 0;
    Task* made = nullptr;
    {
        IrqLock lock;
        made = task_held(main_, &err, lock);
    }
    ASSERT_NE(made, nullptr) << err;
    {
        IrqLock lock;
        task_ref(made);
        made->core_set = CORE_ONE;
    }
    EXPECT_EQ(task_cores(task_handle(made)), static_cast<int>(CORE_ONE));
    EXPECT_EQ(task_cores(KOS_TASK_NONE), -KOS_EBADF);
}
