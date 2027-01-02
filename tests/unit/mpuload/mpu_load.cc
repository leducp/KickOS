// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The PMSAv7 unit at boot and at a load, over the SHIPPING backend
// (arch/arm/common/arch_arm_mpu_pmsav7.cc) and a modelled MPU it writes through the real
// register addresses.

#include "arm_regs_seam.h"

#include <kickos/arch/arch.h>

#include "regs.h"

#include <gtest/gtest.h>

using namespace kickos::testfix;

namespace
{
    constexpr uint32_t MPU_CTRL_ENABLED = kickos::arm::MPU_CTRL_ENABLE
                                          | kickos::arm::MPU_CTRL_HFNMIENA
                                          | kickos::arm::MPU_CTRL_PRIVDEFENA;

    constexpr kickos_arm_mpu_fixed_region ROWS[2] = {{0x60000000u, 0x0300003Fu},
                                                     {0x70000000u, 0x0300003Du}};

    // What a load programs: a task's image and one thread's stack.
    struct Loaded
    {
        struct arch_mpu_encoded task;
        struct arch_mpu_slot stack;
    };

    Loaded set_at(uint32_t base)
    {
        Loaded l = {};
        for (uint32_t i = 0; i < ARCH_MPU_TASK_SLOTS; i++)
        {
            l.task.slot[i].rbar = base + i * 0x1000u;
            l.task.slot[i].rasr = 0x03000013u + 2u * i;
        }
        l.task.slot[5] = {}; // an unused slot
        l.stack = {base + 0x8000u, 0x0300001Bu};
        return l;
    }

    // Loads `l` above `k` fixed rows and checks the whole unit after it.
    void load_and_check(Loaded const& l, size_t k)
    {
        mpu_clear_trace();
        kickos_arch_mpu_load(&l.task, &l.stack);
        EXPECT_TRUE(g_mpu.in_force) << "the thread can still run under the last one's regions";
        EXPECT_EQ(g_mpu.live_moves, 0u) << "a base moved under an enabled descriptor";
        EXPECT_EQ(g_mpu.ctrl_touches, 0u) << "the fixed rows stop with the unit";
        EXPECT_EQ(g_mpu.ctrl, MPU_CTRL_ENABLED);
        EXPECT_EQ(g_mpu.unknown, 0u);
        for (size_t i = 0; i < k; i++)
        {
            EXPECT_EQ(g_mpu.desc[i].touches, 0u) << "fixed row " << i;
            EXPECT_EQ(g_mpu.desc[i].rbar, ROWS[i].base);
            EXPECT_EQ(g_mpu.desc[i].rasr, ROWS[i].rasr);
        }
        EXPECT_EQ(g_mpu.desc[k].rbar, l.stack.rbar);
        EXPECT_EQ(g_mpu.desc[k].rasr, l.stack.rasr);
        for (size_t i = 0; i < ARCH_MPU_TASK_SLOTS; i++)
        {
            EXPECT_EQ(g_mpu.desc[k + 1u + i].rbar, l.task.slot[i].rbar) << "slot " << i;
            EXPECT_EQ(g_mpu.desc[k + 1u + i].rasr, l.task.slot[i].rasr) << "slot " << i;
        }
        for (size_t i = k; i < k + ARCH_MPU_ENCODED_SLOTS; i++)
        {
            EXPECT_EQ(g_mpu.desc[i].touches, 3u) << "descriptor " << i;
        }
        for (size_t i = k + ARCH_MPU_ENCODED_SLOTS; i < g_mpu.dregion; i++)
        {
            EXPECT_EQ(g_mpu.desc[i].rasr, 0u) << "descriptor " << i;
        }
    }
}

// HFNMIENA: inside HardFault and NMI the fixed rows hold only with it.
TEST(MpuLoad, the_boot_enables_the_unit_with_the_fixed_rows_and_nothing_above_them)
{
    mpu_reset(16, ROWS, 2);
    kickos_arm_mpu_init();
    EXPECT_EQ(g_mpu.ctrl, MPU_CTRL_ENABLED);
    EXPECT_TRUE(g_mpu.in_force);
    EXPECT_NE(g_mpu.shcsr & kickos::arm::SHCSR_MEMFAULTENA, 0u);
    EXPECT_EQ(g_mpu.unknown, 0u);
    for (size_t i = 0; i < 2; i++)
    {
        EXPECT_EQ(g_mpu.desc[i].rbar, ROWS[i].base);
        EXPECT_EQ(g_mpu.desc[i].rasr, ROWS[i].rasr);
    }
    for (size_t i = 2; i < MPU_HW_SLOTS; i++)
    {
        EXPECT_EQ(g_mpu.desc[i].rasr, 0u) << "descriptor " << i;
    }
}

TEST(MpuLoad, every_load_writes_every_descriptor_whatever_the_unit_holds)
{
    mpu_reset(8, nullptr, 0);
    kickos_arm_mpu_init();
    Loaded const a = set_at(0x20000000u);
    Loaded const b = set_at(0x20040000u);
    load_and_check(a, 0);
    load_and_check(a, 0);
    load_and_check(b, 0);
}

TEST(MpuLoad, a_load_goes_above_the_fixed_rows_and_leaves_them_in_force)
{
    mpu_reset(16, ROWS, 2);
    kickos_arm_mpu_init();
    load_and_check(set_at(0x20000000u), 2);
    load_and_check(set_at(0x20040000u), 2);
}

TEST(MpuLoadDeathTest, a_part_too_narrow_for_the_fixed_rows_and_a_full_set_is_refused)
{
    mpu_reset(8, ROWS, 1);
    EXPECT_EXIT(kickos_arm_mpu_init(), ::testing::ExitedWithCode(SPIN_EXIT), "");
}
