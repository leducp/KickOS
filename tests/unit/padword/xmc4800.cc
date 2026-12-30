// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The XMC4800's pin word. The addresses are the RM's (V1.3, 26.8.1 and 26.8.2).

#define KICKOS_CHIP_MMAP_H
#include <stdint.h>
namespace kickos::xmc::mmap
{
    constexpr uintptr_t PORT0_BASE = 0x48028000u;
    constexpr uintptr_t PORT_STRIDE = 0x100u;
}

#include "arch/arm/chip/xmc4800/pinmux.h"

#include "fake_file.h"

#include <gtest/gtest.h>

#include <vector>

namespace
{
    namespace pm = kickos::xmc::pinmux;
    using File = FakeFile<uint32_t>;

    constexpr uintptr_t P1_IOCR4 = 0x48028114u;
    constexpr uintptr_t P1_PDR0 = 0x48028140u;
    constexpr uintptr_t P1_PDR1 = 0x48028144u;
    constexpr uint32_t ALT2 = 0x12u;

    constexpr uintptr_t P1_OMR = 0x48028104u;

    // P1_IOCR4 as each change of a level found it.
    std::vector<uint32_t> g_function_at_level;

    volatile uint32_t& watched(uintptr_t address)
    {
        if (address == P1_OMR)
        {
            g_function_at_level.push_back(File::file[P1_IOCR4]);
        }
        return File::at(address);
    }

    class Xmc4800PadWord : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            File::clear();
            g_function_at_level.clear();
        }
    };
}

TEST_F(Xmc4800PadWord, a_word_that_states_no_driver_puts_it_back_at_its_reset_code)
{
    File::file[P1_PDR0] = 0x77777777u;
    ASSERT_EQ(pm::refusal(1u, ALT2), 0);
    pm::write<File::at>(1u, 5u, ALT2);
    EXPECT_EQ(File::file[P1_PDR0], 0x77277777u);
    EXPECT_EQ(File::file[P1_IOCR4], ALT2 << 11);
}

TEST_F(Xmc4800PadWord, the_driver_is_set_before_the_pin_takes_its_function)
{
    uint32_t const medium = pm::PD_ARM | (4u << 5);
    ASSERT_EQ(pm::refusal(1u, ALT2 | medium), 0);
    pm::write<File::at>(1u, 5u, ALT2 | medium);
    EXPECT_EQ(File::file[P1_PDR0], 4u << 20);
    EXPECT_TRUE(File::before(P1_PDR0, P1_IOCR4));
    pm::write<File::at>(1u, 9u, pm::PD_ARM);
    EXPECT_EQ(File::file[P1_PDR1], 0u);
}

// P0.7 and P0.8 are the debug port's at reset: P0_HWSEL reads 0x00014000.
TEST_F(Xmc4800PadWord, a_word_takes_the_pin_back_from_the_hardware)
{
    constexpr uintptr_t P0_HWSEL = 0x48028074u;
    constexpr uintptr_t P0_IOCR4 = 0x48028014u;
    File::file[P0_HWSEL] = 0x00014000u;
    pm::write<File::at>(0u, 7u, 0x10u);
    EXPECT_EQ(File::file[P0_HWSEL], 0x00010000u) << "that pin alone";
    EXPECT_TRUE(File::before(P0_IOCR4, P0_HWSEL));
}

// ETH0's MDIO.
TEST_F(Xmc4800PadWord, a_pin_is_handed_to_its_hardware_and_taken_back)
{
    constexpr uintptr_t P2_HWSEL = 0x48028274u;
    File::file[P2_HWSEL] = 0x00000006u;
    ASSERT_EQ(pm::refusal(2u, pm::HARDWARE), 0);
    pm::write<File::at>(2u, 0u, pm::HARDWARE);
    EXPECT_EQ(File::file[P2_HWSEL], 0x00000005u) << "HWI0 and HWO0, that pin alone";
    EXPECT_EQ(File::file[0x48028210u], 0u) << "an input until its peripheral drives it";
    EXPECT_TRUE(File::before(0x48028210u, P2_HWSEL));
    for (uint32_t word : {0u, pm::RELEASE, 0x11u})
    {
        pm::write<File::at>(2u, 0u, pm::HARDWARE);
        pm::write<File::at>(2u, 0u, word);
        EXPECT_EQ(File::file[P2_HWSEL], 0x00000004u) << word;
    }
}

TEST_F(Xmc4800PadWord, the_other_codes_the_table_reserves_are_refused)
{
    for (uint32_t code : {0x14u, 0x1Cu, 0x0Fu})
    {
        EXPECT_EQ(pm::refusal(2u, code), 0) << code;
    }
    for (uint32_t code : {0x16u, 0x17u, 0x1Du, 0x1Eu, 0x1Fu})
    {
        EXPECT_EQ(pm::refusal(2u, code), -KOS_EINVAL) << code;
    }
}

TEST_F(Xmc4800PadWord, a_word_turns_the_digital_input_of_an_analog_pin_on_and_the_release_off)
{
    constexpr uintptr_t P15_PDISC = 0x48028F60u;
    File::file[P15_PDISC] = 0xF3FCu; // as it resets
    pm::write<File::at>(15u, 8u, 0u);
    EXPECT_EQ(File::file[P15_PDISC], 0xF2FCu);
    ASSERT_EQ(pm::refusal(15u, pm::RELEASE), 0);
    pm::write<File::at>(15u, 9u, 0x02u);
    pm::write<File::at>(15u, 8u, pm::RELEASE);
    EXPECT_EQ(File::file[P15_PDISC], 0xF1FCu) << "off again, and its neighbour's still on";
    pm::write<File::at>(15u, 9u, pm::RELEASE);
    EXPECT_EQ(File::file[P15_PDISC], 0xF3FCu);
    EXPECT_EQ(File::file[0x48028F18u], 0u) << "with no pull";
    EXPECT_EQ(pm::refusal(15u, pm::RELEASE | 0x02u), -KOS_EINVAL) << "it goes alone";
    pm::write<File::at>(2u, 8u, 0u);
    EXPECT_EQ(File::file.count(0x48028260u), 0u) << "read only on the other ports";
}

// Pn_IOCR holds the direction and the drain in one field: the level changes under an input.
TEST_F(Xmc4800PadWord, an_output_shows_no_other_level)
{
    constexpr uintptr_t P1_OUT = 0x48028100u;
    constexpr uint32_t DRAINED = 0x18u;
    File::file[P1_IOCR4] = 0x10u << 11;
    pm::write<watched>(1u, 5u, DRAINED | pm::OUT_HIGH);
    EXPECT_EQ(g_function_at_level, std::vector<uint32_t>{0u}) << "an input while the level changes";
    EXPECT_EQ(File::file[P1_OMR], 1u << 5);
    EXPECT_EQ(File::file[P1_IOCR4], DRAINED << 11);
    File::clear();
    File::file[P1_OUT] = 1u << 5;
    pm::write<File::at>(1u, 5u, 0x10u | pm::OUT_LOW);
    EXPECT_EQ(File::file[P1_OMR], 1u << 21);
    File::clear();
    File::file[P1_OUT] = 1u << 5;
    pm::write<File::at>(1u, 5u, 0x10u | pm::OUT_HIGH);
    EXPECT_EQ(File::file.count(P1_OMR), 0u) << "one that drives its level already keeps driving it";
    EXPECT_EQ(pm::refusal(1u, 0x10u | pm::OUT_LOW), 0);
    EXPECT_EQ(pm::refusal(1u, pm::OUT_LOW), -KOS_EINVAL) << "an input";
    EXPECT_EQ(pm::refusal(1u, ALT2 | pm::OUT_LOW), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(1u, 0x10u | pm::OUT_LOW | pm::OUT_HIGH), -KOS_EINVAL);
}

TEST_F(Xmc4800PadWord, an_analog_port_has_no_driver_to_set)
{
    EXPECT_EQ(pm::refusal(14u, 0x02u), 0);
    pm::write<File::at>(14u, 0u, 0x02u);
    EXPECT_EQ(File::file.count(0x48028E40u), 0u);
    EXPECT_EQ(File::file.count(0x48028E00u), 0u) << "a latch read for a word that states no level";
    EXPECT_EQ(pm::refusal(14u, pm::PD_ARM), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(14u, 0x10u | pm::OUT_HIGH), -KOS_EINVAL) << "nor a level";
    EXPECT_EQ(pm::refusal(1u, 1u << 5), -KOS_EINVAL) << "a driver code the word does not arm";
    EXPECT_EQ(pm::refusal(1u, 1u << 12), -KOS_EINVAL);
}
