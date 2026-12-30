// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The last thread of a task to end hands every device window the task holds to
// arch_periph_disable, once each, and only device windows. The seam's recorder also reads whether
// the window was still the task's at the call: dropped first, a supervisor could start a second
// holder on it and have the late disable close that holder's block.

#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>

#include "kseam_test.h"

#include <stdint.h>

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            class WindowClose : public KSeam
            {
            };

            constexpr int SLOT_DYING = 0;
            constexpr int SLOT_PEER = 1;
            constexpr int SLOT_OTHER = 2;
            constexpr uint8_t PRIO_LOW = 4;
            constexpr uint8_t PRIO_MID = 5;

            constexpr uintptr_t WINDOW_A = 0x4002C000u;
            constexpr uintptr_t WINDOW_B = 0x40040000u;
            constexpr uintptr_t WINDOW_PEER = 0x4006A000u;
            constexpr uintptr_t MEMORY = 0x20001000u;
            constexpr size_t SIZE = 0x40u;
            constexpr uint32_t DEVICE = ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_DEV;

            void hold(Task* t, uintptr_t base, uint32_t attr)
            {
                EXPECT_TRUE(t->set.add(base, SIZE, attr));
            }

            bool holds_device(Task const* t)
            {
                for (arch_mpu_region const& r : t->set)
                {
                    if ((r.attr & ARCH_MPU_DEV) != 0)
                    {
                        return true;
                    }
                }
                return false;
            }
        }

        TEST_F(WindowClose, a_tasks_last_death_closes_each_block_it_held)
        {
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            Task* const own = task(0);
            join_task(c, own);
            join_task(peer, task(1));
            hold(own, WINDOW_A, DEVICE);
            hold(own, MEMORY, ARCH_MPU_R | ARCH_MPU_W);
            hold(own, WINDOW_B, DEVICE);
            kernel().current(kickos_kernel_core()) = c;

            run_exit(0);

            ASSERT_EQ(g_periph_disables, 2u) << "one disable per device window, none for memory";
            EXPECT_EQ(g_periph_disabled[0], WINDOW_A);
            EXPECT_EQ(g_periph_disabled[1], WINDOW_B);
            EXPECT_EQ(g_periph_disables_held, 2u)
                << "each block closes while its window is still the task's";
            EXPECT_FALSE(holds_device(own)) << "and the windows are released after";
        }

        // Neither the end of one thread nor a fault, which ends the whole group, closes anything
        // while a slain peer has not reached its exit: it may still be running on another core.
        TEST_F(WindowClose, a_death_that_is_not_the_last_closes_nothing)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            // The last thread of the system would end it.
            join_task(seat_pool(SLOT_OTHER, PRIO_LOW), task(1));
            hold(group, WINDOW_A, DEVICE);
            hold(group, WINDOW_PEER, DEVICE);
            kernel().current(kickos_kernel_core()) = c;

            run_exit_faulted(0);

            EXPECT_EQ(g_periph_disables, 0u);
            EXPECT_TRUE(holds_device(group)) << "the slain peer has not reached its exit yet";

            kernel().current(kickos_kernel_core()) = peer;
            run_exit(0);

            EXPECT_EQ(g_periph_disables, 2u);
            EXPECT_EQ(g_periph_disables_held, 2u);
            EXPECT_FALSE(holds_device(group));
        }

        TEST_F(WindowClose, a_death_holding_no_window_closes_nothing)
        {
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            Task* const own = task(0);
            join_task(c, own);
            join_task(peer, task(1));
            hold(own, MEMORY, ARCH_MPU_R | ARCH_MPU_W);
            kernel().current(kickos_kernel_core()) = c;

            run_exit(0);

            EXPECT_EQ(g_periph_disables, 0u);
        }
    }
}
