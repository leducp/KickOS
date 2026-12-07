// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A pad's mux and daisy written for a PINMUX holder, over a register file that records every
// address touched. The addresses are worked out here, not taken from the header: GPIO_AD_B0_00's
// SW_MUX_CTL_PAD is IOMUXC + 0x0BC, GPIO_AD_B0_03's + 0x0C8, LPUART6_RX_SELECT_INPUT + 0x550, whose
// value 1 selects GPIO_AD_B0_03 in ALT2 (RM 11.6.336).

#include "arch/arm/chip/imxrt1062/pinmux.h"

#include <gtest/gtest.h>

#include <map>
#include <stdint.h>

namespace
{
    namespace pm = kickos::imxrt1062::pinmux;

    constexpr uintptr_t MUX_AD_B0_00 = 0x401F80BCu;
    constexpr uintptr_t MUX_AD_B0_03 = 0x401F80C8u;
    constexpr uintptr_t LPUART6_RX_SELECT = 0x401F8550u;

    constexpr uint32_t ALT2 = 2u;
    constexpr uint32_t ALT5 = 5u;

    std::map<uintptr_t, uint32_t> g_file;

    volatile uint32_t& fake(uintptr_t address)
    {
        return g_file[address];
    }

    constexpr uint32_t daisy(uint32_t index, uint32_t value)
    {
        return pm::HAS_DAISY | (index << 8) | (value << 20);
    }

    class ImxrtPinmux : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            g_file.clear();
        }
    };
}

TEST_F(ImxrtPinmux, the_console_rx_daisy_is_refused_through_any_other_pad)
{
    EXPECT_EQ(pm::set(1u, 0u, ALT2 | daisy(0u, 1u), fake), -KOS_EINVAL);
    EXPECT_TRUE(g_file.empty());
}

TEST_F(ImxrtPinmux, a_daisy_value_the_row_does_not_give_is_refused)
{
    EXPECT_EQ(pm::set(1u, 3u, ALT2 | daisy(0u, 0u), fake), -KOS_EINVAL);
    EXPECT_TRUE(g_file.empty());
}

TEST_F(ImxrtPinmux, a_daisy_with_a_mux_mode_the_row_does_not_give_is_refused)
{
    EXPECT_EQ(pm::set(1u, 3u, ALT5 | daisy(0u, 1u), fake), -KOS_EINVAL);
    EXPECT_TRUE(g_file.empty());
}

TEST_F(ImxrtPinmux, a_daisy_index_past_the_table_is_refused)
{
    EXPECT_EQ(pm::set(1u, 3u, ALT2 | daisy(1u, 1u), fake), -KOS_EINVAL);
    EXPECT_TRUE(g_file.empty());
}

TEST_F(ImxrtPinmux, the_row_pair_writes_its_mux_and_daisy)
{
    uint32_t const sion = 1u << 4;
    EXPECT_EQ(pm::set(1u, 3u, sion | ALT2 | daisy(0u, 1u), fake), 0);
    EXPECT_EQ(g_file.size(), 2u);
    EXPECT_EQ(g_file[MUX_AD_B0_03], sion | ALT2);
    EXPECT_EQ(g_file[LPUART6_RX_SELECT], 1u);
}

TEST_F(ImxrtPinmux, a_mux_without_daisy_leaves_every_select_input_alone)
{
    EXPECT_EQ(pm::set(1u, 0u, ALT5, fake), 0);
    EXPECT_EQ(g_file.size(), 1u);
    EXPECT_EQ(g_file[MUX_AD_B0_00], ALT5);
}
