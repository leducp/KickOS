// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The CV1800B's pin word: what one call writes for a pad of each kind, and what it refuses. Expected
// values from Sophgo's CV180xb-Pinout-v1.xlsx, sheets 1 and 3.

#include "arch/riscv/chip/cv1800b/pinmux.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    namespace pm = kickos::cv1800b::pinmux;

    constexpr uint32_t GPIO = 0x3000u;
    constexpr uint32_t NO_PULL = 0x010u;
    constexpr uint32_t PULL_UP = 0x014u;
    constexpr uint32_t PULL_DOWN = 0x018u;
    constexpr uint32_t KEEPER = 0x410u;

    void expect_plan(pm::Plan const& p, uintptr_t control, uint32_t control_value, uintptr_t function, uint32_t value)
    {
        ASSERT_EQ(p.rc, 0);
        EXPECT_EQ(p.control, control);
        EXPECT_EQ(p.control_value, control_value);
        EXPECT_EQ(p.function, function);
        EXPECT_EQ(p.function_value, value);
    }
}

TEST(Cv1800bPinmux, AWordThatStatesNothingWritesThePadsResetValue)
{
    expect_plan(pm::plan(KICKOS_PIN_UART0_TX, 0u), 0x0300190Cu, 0x44u, 0x03001024u, 0u);
    expect_plan(pm::plan(KICKOS_PIN_SD0_PWR_EN, GPIO), 0x03001904u, 0x48u, 0x0300101Cu, 3u);
    expect_plan(pm::plan(KICKOS_PIN_SD1_CLK, GPIO), 0x0502704Cu, 0x48u, 0x030010A0u, 3u);
    expect_plan(pm::plan(KICKOS_PIN_PWR_SEQ2, GPIO), 0x05027010u, 0x48u, 0x03001068u, 3u);
    expect_plan(pm::plan(KICKOS_PIN_USB_VBUS_DET, GPIO), 0x03001808u, 0x40u, 0x030010ACu, 3u);
}

TEST(Cv1800bPinmux, EachFieldReachesItsBits)
{
    constexpr uint32_t PAD = KICKOS_PIN_UART0_RX; // pulled up at reset
    constexpr uint32_t DS_RESET = 0x40u;
    EXPECT_EQ(pm::plan(PAD, NO_PULL).control_value, DS_RESET);
    EXPECT_EQ(pm::plan(PAD, PULL_UP).control_value, DS_RESET | 0x04u);
    EXPECT_EQ(pm::plan(PAD, PULL_DOWN).control_value, DS_RESET | 0x08u);
    EXPECT_EQ(pm::plan(PAD, NO_PULL | 0x40u).control_value, 0x00u) << "drive 0";
    EXPECT_EQ(pm::plan(PAD, NO_PULL | 0xA0u).control_value, 0xE0u) << "drive 7";
    EXPECT_EQ(pm::plan(PAD, NO_PULL | 0x100u).control_value, DS_RESET | 0x100u) << "the Schmitt trigger";
    EXPECT_EQ(pm::plan(PAD, NO_PULL | 0x800u).control_value, DS_RESET | 0x800u) << "the slow slew";
    EXPECT_EQ(pm::plan(KICKOS_PIN_ADC1, KEEPER).control_value, DS_RESET | 0x400u);
    EXPECT_EQ(pm::plan(KICKOS_PIN_ADC1, NO_PULL | 0x300u).control_value, DS_RESET | 0x300u);
}

TEST(Cv1800bPinmux, AFieldThePadLacksIsRefused)
{
    EXPECT_EQ(pm::plan(KICKOS_PIN_UART0_RX, KEEPER).rc, -KOS_EINVAL);
    EXPECT_EQ(pm::plan(KICKOS_PIN_UART0_RX, 0x200u).rc, -KOS_EINVAL) << "ST[1]";
    EXPECT_EQ(pm::plan(KICKOS_PIN_ADC1, 0x80u).rc, -KOS_EINVAL) << "DS[2]";
    for (uint32_t const word : {PULL_UP, PULL_DOWN, KEEPER, 0x20u, 0x40u, 0x100u, 0x800u})
    {
        EXPECT_EQ(pm::plan(KICKOS_PIN_PAD_AUD_AOUTR, GPIO | word).rc, -KOS_EINVAL) << std::hex << word;
    }
}

TEST(Cv1800bPinmux, APadWithNoControlRegisterTakesItsFunctionAlone)
{
    expect_plan(pm::plan(KICKOS_PIN_PAD_AUD_AOUTR, GPIO), 0u, 0u, 0x0300112Cu, 3u);
    expect_plan(pm::plan(KICKOS_PIN_PAD_ETH_TXP, GPIO | NO_PULL), 0u, 0u, 0x030010C0u, 3u);
}

TEST(Cv1800bPinmux, ABitNoFieldTakesIsRefused)
{
    for (uint32_t const word : {0x1u, 0x2u, 0x8000u, 0x80000000u})
    {
        EXPECT_EQ(pm::plan(KICKOS_PIN_UART0_RX, word).rc, -KOS_EINVAL) << std::hex << word;
    }
    EXPECT_EQ(pm::plan(KICKOS_PIN_UART0_RX, 0x4u).rc, -KOS_EINVAL) << "a pull the word does not state";
}

TEST(Cv1800bPinmux, APinWithNoPadIsRefused)
{
    EXPECT_EQ(pm::plan(0u, GPIO).rc, -KOS_EINVAL);
    EXPECT_EQ(pm::plan(KICKOS_CHIP_PIN_COUNT, GPIO).rc, -KOS_EINVAL);
}
