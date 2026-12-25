// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a pin word writes of an STM32F411 port, and in which order. The offsets are RM0383's: MODER
// 0x00, OTYPER 0x04, OSPEEDR 0x08, PUPDR 0x0C, BSRR 0x18, AFRL 0x20, AFRH 0x24.

#include "arch/arm/chip/stm32f411/pinmux.h"

#include <gtest/gtest.h>

#include <map>
#include <stdint.h>
#include <vector>

namespace
{
    namespace pm = kickos::stm32f411::pinmux;

    constexpr uintptr_t PORT = 0x40021000u;
    constexpr uint32_t OUTPUT = 1u;
    constexpr uint32_t AF5 = 2u | (5u << 4);

    std::map<uintptr_t, uint32_t> g_file;
    // Each register's offset at its first access.
    std::vector<uintptr_t> g_order;

    volatile uint32_t& fake(uintptr_t address)
    {
        if (g_order.empty() or g_order.back() != address - PORT)
        {
            g_order.push_back(address - PORT);
        }
        return g_file[address];
    }

    class F411Pinmux : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            g_file.clear();
            g_order.clear();
        }
    };
}

TEST_F(F411Pinmux, the_drain_then_the_function_come_before_the_pin_is_routed_to_it)
{
    g_file[PORT + 0x20u] = 0xFFFFFFFFu;
    g_file[PORT] = 0xFFFFFFFFu;
    pm::write<fake>(PORT, 5u, AF5);
    EXPECT_EQ(g_order, (std::vector<uintptr_t>{0x04u, 0x20u, 0x08u, 0x0Cu, 0x00u}));
    EXPECT_EQ(g_file[PORT + 0x20u], 0xFF5FFFFFu);
    EXPECT_EQ(g_file[PORT], 0xFFFFFBFFu);
}

TEST_F(F411Pinmux, the_upper_pins_are_selected_in_the_second_word)
{
    pm::write<fake>(PORT, 13u, AF5);
    EXPECT_EQ(g_file[PORT + 0x24u], 5u << 20);
    EXPECT_EQ(g_file.count(PORT + 0x20u), 0u);
}

TEST_F(F411Pinmux, an_output_is_preset_before_it_drives_and_selects_no_function)
{
    pm::write<fake>(PORT, 3u, OUTPUT | pm::OUT_HIGH);
    EXPECT_EQ(g_order, (std::vector<uintptr_t>{0x18u, 0x04u, 0x08u, 0x0Cu, 0x00u}));
    EXPECT_EQ(g_file[PORT + 0x18u], 1u << 3);
    EXPECT_EQ(g_file[PORT], 1u << 6);
}

TEST_F(F411Pinmux, an_open_drain_line_is_never_driven_high)
{
    pm::write<fake>(PORT, 3u, OUTPUT | pm::OPEN_DRAIN | pm::OUT_HIGH);
    EXPECT_EQ(g_order, (std::vector<uintptr_t>{0x04u, 0x18u, 0x08u, 0x0Cu, 0x00u})) << "the drain, then the level";
    g_order.clear();
    pm::write<fake>(PORT, 3u, OUTPUT | pm::OUT_LOW);
    EXPECT_EQ(g_order, (std::vector<uintptr_t>{0x18u, 0x04u, 0x08u, 0x0Cu, 0x00u})) << "low, then no drain";
    EXPECT_EQ(g_file[PORT + 0x18u], 1u << 19);
    g_order.clear();
    pm::write<fake>(PORT, 3u, 0u);
    EXPECT_EQ(g_order, (std::vector<uintptr_t>{0x00u, 0x04u, 0x08u, 0x0Cu, 0x00u})) << "an input first";
    EXPECT_EQ(pm::refusal(pm::OUT_LOW), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(OUTPUT | pm::OUT_LOW | pm::OUT_HIGH), -KOS_EINVAL);
}

TEST_F(F411Pinmux, the_pad_settings_reach_their_own_registers)
{
    uint32_t const word = AF5 | pm::OPEN_DRAIN | (2u << 10) | (1u << 12);
    EXPECT_EQ(pm::refusal(word), 0);
    pm::write<fake>(PORT, 5u, word);
    EXPECT_EQ(g_file[PORT + 0x04u], 1u << 5);
    EXPECT_EQ(g_file[PORT + 0x08u], 2u << 10);
    EXPECT_EQ(g_file[PORT + 0x0Cu], 1u << 10);
}

TEST_F(F411Pinmux, a_word_that_states_no_pad_puts_it_back_at_zero)
{
    for (uintptr_t const reg : {0x04u, 0x08u, 0x0Cu})
    {
        g_file[PORT + reg] = 0xFFFFFFFFu;
    }
    pm::write<fake>(PORT, 5u, AF5);
    EXPECT_EQ(g_file[PORT + 0x04u], ~(1u << 5));
    EXPECT_EQ(g_file[PORT + 0x08u], ~(3u << 10));
    EXPECT_EQ(g_file[PORT + 0x0Cu], ~(3u << 10));
}

TEST_F(F411Pinmux, a_function_outside_its_mode_and_an_undefined_bit_are_refused)
{
    EXPECT_EQ(pm::refusal(AF5), 0);
    EXPECT_EQ(pm::refusal(OUTPUT | pm::OUT_HIGH), 0);
    EXPECT_EQ(pm::refusal(OUTPUT | (5u << 4)), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(0u | pm::OUT_HIGH), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(OUTPUT | (3u << 12)), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(OUTPUT | (1u << 15)), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(OUTPUT | (1u << 2)), -KOS_EINVAL);
}
