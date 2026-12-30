// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A task's capability table over a slab that is exactly the init's and the task's: as wide as its
// CAP_SLOTS budget, taken whole at the attach, kept while a thread of the task is left, and given
// back whole at the end of the last one's teardown, so the next incarnation finds every chunk.

#include "../common/seam_pools.h"

#include <kickos/budget.h>
#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/pools.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include "kseam_test.h"

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            class RunReturn : public KSeam
            {
            };

            constexpr uint32_t SLOTS = KICKOS_SEAM_BUDGET_CAP_SLOTS;
            constexpr int SLOT_BYSTANDER = 0;
            constexpr uint8_t PRIO_LOW = 4;
            constexpr uint8_t PRIO_MID = 5;

            uint32_t usage(Task const* t)
            {
                IrqLock lock;
                return task_usage(t, BudgetKind::CAP_SLOTS);
            }

            bool attach(Task* t)
            {
                IrqLock lock;
                return task_caps_attach(t);
            }

            Thread* member(Task* group, int slot)
            {
                Thread* const t = seat_pool(slot, PRIO_MID);
                join_task(t, group);
                return t;
            }

            void exits(Thread* t)
            {
                kernel().current(kickos_kernel_core()) = t;
                run_exit(0);
            }
        }

        TEST_F(RunReturn, a_table_is_as_wide_as_its_task_s_budget)
        {
            Task* const group = task(0);
            EXPECT_EQ(usage(group), 0u);
            ASSERT_TRUE(attach(group));
            EXPECT_EQ(group->caps.width, SLOTS);
            EXPECT_EQ(usage(group), SLOTS);
            EXPECT_EQ(kickos_kernel_pools.cap_chunk_count * KCAP_CHUNK_SLOTS, 2u * SLOTS)
                << "fixture: the slab is the init's table and this one";
            Task* const init = task(1);
            ASSERT_TRUE(attach(init));
            Task* const over = task(2);
            EXPECT_FALSE(attach(over)) << "a slab with no chunk left seated a table";
            EXPECT_EQ(over->caps.width, 0u);
            EXPECT_EQ(over->caps.chunks, nullptr);
        }

        TEST_F(RunReturn, a_table_outlives_each_thread_but_the_last)
        {
            (void)seat_pool(SLOT_BYSTANDER, PRIO_LOW);
            Task* const other = task(1);
            ASSERT_TRUE(attach(other));
            Task* const group = task(0);
            ASSERT_TRUE(attach(group));
            Thread* const a = member(group, 1);
            Thread* const b = member(group, 2);
            uint32_t note = KCAP_INVALID;
            ASSERT_EQ(notify_create(a, &note), 0);

            exits(a);
            EXPECT_EQ(usage(group), SLOTS);
            {
                IrqLock lock;
                EXPECT_NE(cap_lookup(b, note), nullptr) << "the ended thread's handle went with it";
            }

            exits(b);
            EXPECT_EQ(usage(group), 0u) << "the last exit kept the table";
            // Nothing else was free: the next incarnation's table is the chunks that came back.
            Task* const next = task(2);
            EXPECT_TRUE(attach(next));
        }
    }
}
