// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What <kickos/driver/window.h> answers an engine for the place it was handed.

#include <kickos/driver/window.h>

#include "window_fake.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    constexpr uint32_t PLACE = 2u;
    constexpr uintptr_t BASE = 0x40001000u;
}

TEST(DeviceWindow, only_a_device_window_as_long_as_the_block_answers_its_base)
{
    kickos::test::g_window = {PLACE, BASE, 0x40u, KOS_WINDOW_DEVICE, nullptr};
    EXPECT_EQ(kos_device_block_regs(PLACE, 0x40u), BASE);
    EXPECT_EQ(kos_device_window_regs(PLACE), BASE);
    EXPECT_EQ(kos_device_block_regs(PLACE, 0x41u), 0u) << "a window shorter than the block";
    EXPECT_EQ(kos_device_window_regs(PLACE + 1u), 0u) << "an empty place";

    kickos::test::g_window.kind = KOS_WINDOW_MEMORY;
    EXPECT_EQ(kos_device_window_regs(PLACE), 0u) << "a window that is no device's";
}
