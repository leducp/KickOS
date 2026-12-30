// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A pad's mux and daisy written for its pin's holder, over a register file that records every
// address touched. The addresses are worked out here, not taken from the header: GPIO_AD_B0_00's
// SW_MUX_CTL_PAD is IOMUXC + 0x0BC, GPIO_AD_B0_03's + 0x0C8, LPUART6_RX_SELECT_INPUT + 0x550, whose
// value 1 selects GPIO_AD_B0_03 in ALT2 (RM 11.6.336), and each port's edge pads as RM 11.6 lists
// them.

#include "arch/arm/chip/imxrt1062/pinmux.h"

#include <gtest/gtest.h>

#include <map>
#include <stdint.h>

namespace
{
    namespace pm = kickos::imxrt1062::pinmux;

    constexpr uintptr_t MUX_AD_B0_00 = 0x401F80BCu;
    // SW_PAD_CTL_PAD_GPIO_EMC_00 is at 0x204 and SW_MUX_CTL_PAD_GPIO_EMC_00 at 0x014.
    constexpr uintptr_t PAD_FROM_MUX = 0x1F0u;
    constexpr uintptr_t PAD_AD_B0_00 = MUX_AD_B0_00 + PAD_FROM_MUX;
    constexpr uintptr_t MUX_AD_B0_03 = 0x401F80C8u;
    constexpr uintptr_t LPUART6_RX_SELECT = 0x401F8550u;

    constexpr uint32_t ALT2 = 2u;
    constexpr uint32_t ALT5 = 5u;

    std::map<uintptr_t, uint32_t> g_file;

    volatile uint32_t& fake(uintptr_t address)
    {
        return g_file[address];
    }

    constexpr uint32_t daisy(uint32_t value)
    {
        return pm::HAS_DAISY | (value << 20);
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
    EXPECT_EQ(pm::set<fake>(1u, 0u, ALT2 | daisy(1u)), -KOS_EINVAL);
    EXPECT_TRUE(g_file.empty());
}

TEST_F(ImxrtPinmux, a_daisy_value_the_row_does_not_give_is_refused)
{
    EXPECT_EQ(pm::set<fake>(1u, 3u, ALT2 | daisy(0u)), -KOS_EINVAL);
    EXPECT_TRUE(g_file.empty());
}

TEST_F(ImxrtPinmux, a_daisy_with_a_mux_mode_the_row_does_not_give_is_refused)
{
    EXPECT_EQ(pm::set<fake>(1u, 3u, ALT5 | daisy(1u)), -KOS_EINVAL);
    EXPECT_TRUE(g_file.empty());
}

TEST_F(ImxrtPinmux, a_daisy_value_the_word_does_not_arm_is_refused)
{
    EXPECT_EQ(pm::set<fake>(1u, 3u, ALT2 | (1u << 20)), -KOS_EINVAL);
    EXPECT_TRUE(g_file.empty());
}

TEST_F(ImxrtPinmux, the_row_pair_writes_its_mux_and_daisy)
{
    uint32_t const sion = 1u << 4;
    EXPECT_EQ(pm::set<fake>(1u, 3u, sion | ALT2 | daisy(1u)), 0);
    EXPECT_EQ(g_file.size(), 3u);
    EXPECT_EQ(g_file[MUX_AD_B0_03], sion | ALT2);
    EXPECT_EQ(g_file[LPUART6_RX_SELECT], 1u);
}

TEST_F(ImxrtPinmux, each_input_of_the_enet_comes_from_its_pad_on_b1)
{
    struct Input
    {
        uint32_t pin;
        uint32_t alt;
        uintptr_t select;
        uint32_t value;
    };
    // GPIO_B1_04, 05, 06, 10, 11 and 15 are GPIO2's pins 20 to 31 (RM 11.6.263 to 11.6.268).
    constexpr Input INPUTS[] = {
        {20u, 3u, 0x401F8434u, 1u}, {21u, 3u, 0x401F8438u, 1u}, {22u, 3u, 0x401F843Cu, 1u},
        {26u, 6u, 0x401F842Cu, 1u}, {27u, 3u, 0x401F8440u, 1u}, {31u, 0u, 0x401F8430u, 2u},
    };
    for (Input const& i : INPUTS)
    {
        g_file.clear();
        EXPECT_EQ(pm::set<fake>(2u, i.pin, i.alt | daisy(i.value)), 0) << i.pin;
        EXPECT_EQ(g_file.size(), 3u);
        EXPECT_EQ(g_file[i.select], i.value) << i.pin;
        g_file.clear();
        EXPECT_EQ(pm::set<fake>(2u, i.pin, i.alt | daisy(i.value + 1u)), -KOS_EINVAL) << i.pin;
        EXPECT_TRUE(g_file.empty());
    }
}

TEST_F(ImxrtPinmux, a_mux_without_daisy_leaves_every_select_input_alone)
{
    EXPECT_EQ(pm::set<fake>(1u, 0u, ALT5), 0);
    EXPECT_EQ(g_file.size(), 2u);
    EXPECT_EQ(g_file[MUX_AD_B0_00], ALT5);
    EXPECT_EQ(g_file[PAD_AD_B0_00], 0x10B0u) << "a word that states no pad takes the reset value";
}

TEST_F(ImxrtPinmux, each_pad_field_reaches_its_place)
{
    struct Field
    {
        uint32_t word;
        uint32_t pad;
    };
    // DSE, SPEED, SRE, ODE, PKE, PUE, PUS and HYS (RM 11.6.169).
    constexpr Field FIELDS[] = {
        {7u << 6, 7u << 3},   {3u << 9, 3u << 6},   {1u << 11, 1u << 0},   {1u << 12, 1u << 11},
        {1u << 13, 1u << 12}, {1u << 14, 1u << 13}, {3u << 17, 3u << 14}, {1u << 19, 1u << 16},
    };
    for (Field const& f : FIELDS)
    {
        EXPECT_EQ(pm::set<fake>(1u, 0u, ALT5 | pm::PAD_WRITE | f.word), 0);
        EXPECT_EQ(g_file[PAD_AD_B0_00], f.pad);
        EXPECT_EQ(pm::set<fake>(1u, 0u, ALT5 | f.word), -KOS_EINVAL) << "a field the word does not arm";
    }
}

TEST_F(ImxrtPinmux, each_port_s_pins_reach_their_own_pads)
{
    struct Pad
    {
        uint32_t port;
        uint32_t pin;
        uintptr_t mux;
    };
    // GPIO_AD_B1_15, GPIO_B1_15, GPIO_SD_B1_11, GPIO_SD_B0_00, GPIO_SD_B0_05, GPIO_EMC_32,
    // GPIO_EMC_41, GPIO_EMC_00 and GPIO_EMC_31.
    constexpr Pad PADS[] = {
        {1u, 31u, 0x401F8138u}, {2u, 31u, 0x401F81B8u}, {3u, 11u, 0x401F8200u},
        {3u, 12u, 0x401F81BCu}, {3u, 17u, 0x401F81D0u}, {3u, 18u, 0x401F8094u},
        {3u, 27u, 0x401F80B8u}, {4u, 0u, 0x401F8014u},  {4u, 31u, 0x401F8090u},
    };
    for (Pad const& p : PADS)
    {
        g_file.clear();
        EXPECT_EQ(pm::set<fake>(p.port, p.pin, ALT5), 0);
        EXPECT_EQ(g_file.size(), 2u);
        EXPECT_EQ(g_file.count(p.mux + PAD_FROM_MUX), 1u) << "port " << p.port << " pin " << p.pin;
        EXPECT_EQ(g_file.count(p.mux), 1u) << "port " << p.port << " pin " << p.pin;
    }
}

TEST_F(ImxrtPinmux, a_bit_the_word_does_not_define_is_refused)
{
    EXPECT_EQ(pm::set<fake>(1u, 0u, ALT5 | (1u << 15)), -KOS_EINVAL);
    EXPECT_EQ(pm::set<fake>(1u, 0u, ALT5 | (1u << 24)), -KOS_EINVAL);
    EXPECT_TRUE(g_file.empty());
}
