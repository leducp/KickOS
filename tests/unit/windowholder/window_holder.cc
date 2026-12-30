// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// dev_window_free and dev_window_held_by over the real task pool: a task whose set carries an
// overlapping device region holds the window, whatever its threads do, and an adjacent region or a
// memory region holds nothing.

#include <kickos/instance.h>
#include <kickos/kernel.h>

#include <gtest/gtest.h>

#include <stdint.h>

extern "C" uint32_t arch_mpu_encode(arch_mpu_region const*, size_t n, arch_mpu_encoded* out)
{
    out->seated = static_cast<uint32_t>((1ull << n) - 1u);
    return out->seated;
}

namespace
{
    using kickos::Task;

    constexpr uintptr_t WINDOW = 0x40000000u;
    constexpr size_t SIZE = 0x100u;
    constexpr uint32_t DEVICE = ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_DEV;

    Task* task(int slot)
    {
        return &kickos::kernel().tasks()[slot];
    }

    class WindowHolder : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            for (Task& t : kickos::kernel().tasks())
            {
                t.set.clear();
            }
        }
    };
}

TEST_F(WindowHolder, a_holder_is_found_and_told_from_another_task)
{
    ASSERT_TRUE(task(1)->set.add(WINDOW, SIZE, DEVICE));
    EXPECT_FALSE(kickos::dev_window_free(WINDOW, SIZE));
    EXPECT_FALSE(kickos::dev_window_free(WINDOW + SIZE - 1u, SIZE)) << "one byte of it";
    EXPECT_TRUE(kickos::dev_window_held_by(WINDOW, SIZE, task(1)));
    EXPECT_FALSE(kickos::dev_window_held_by(WINDOW, SIZE, task(2)));
    EXPECT_FALSE(kickos::dev_window_held_by(WINDOW, SIZE, nullptr));
}

TEST_F(WindowHolder, a_released_an_adjacent_and_a_memory_region_hold_nothing)
{
    ASSERT_TRUE(task(2)->set.add(WINDOW, SIZE, DEVICE));
    task(2)->set.clear();
    ASSERT_TRUE(task(2)->set.add(WINDOW + SIZE, SIZE, DEVICE));
    ASSERT_TRUE(task(1)->set.add(WINDOW, SIZE, ARCH_MPU_R | ARCH_MPU_W));
    EXPECT_TRUE(kickos::dev_window_free(WINDOW, SIZE));
    EXPECT_FALSE(kickos::dev_window_held_by(WINDOW, SIZE, task(2)));
}
