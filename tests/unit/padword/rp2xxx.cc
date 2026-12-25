// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RP2040's and the RP2350's pin word. The pad bits are the datasheets' (RP-008371-DS-1, 2.19.6.3;
// RP-008373-DS-2, 9.11.3).

#include "arch/arm/chip/rp2xxx/pinmux.h"

#include "fake_file.h"

#include <gtest/gtest.h>

namespace
{
    namespace rp = kickos::rp2xxx;
    using File = FakeFile<uint32_t>;

    constexpr rp::PinRegs REGS = {0x18u, 0x20u, 0x38u, 0x40u, 0x100u, 0x200u};
    constexpr uint32_t ISO = 1u << 8;
    constexpr uint32_t OD = 1u << 7;
    constexpr uint32_t IE = 1u << 6;
    constexpr rp::PadBits RP2350 = {ISO, OD, IE};
    constexpr uint32_t UART = 2u;

    uint32_t pad_after(uint32_t found, uint32_t func)
    {
        File::clear();
        File::file[REGS.pad] = found;
        rp::write_pin<File::at>(REGS, RP2350, 33u, func);
        return File::file[REGS.pad];
    }
}

TEST(Rp2xxxPadWord, the_pad_takes_the_word_s_settings_and_loses_the_last_holder_s)
{
    // Found: isolated, output disabled, 12 mA, pulled up, fast.
    uint32_t const found = ISO | OD | 0x39u;
    EXPECT_EQ(pad_after(found, UART | rp::PIN_DRIVE), 0x16u);
    EXPECT_EQ(pad_after(found, UART | rp::PIN_DRIVE | rp::PIN_PAD | (0x2Au << 10)), 0x2Au);
    EXPECT_EQ(pad_after(0u, UART | rp::PIN_INPUT), IE | 0x16u);
}

TEST(Rp2xxxPadWord, a_word_without_an_enable_leaves_it_as_found)
{
    EXPECT_EQ(pad_after(IE | OD, UART), IE | OD | 0x16u);
}

TEST(Rp2xxxPadWord, the_pad_is_set_before_the_function_and_the_output_enable_is_settled)
{
    (void)pad_after(0u, UART | rp::PIN_DRIVE);
    EXPECT_TRUE(File::before(REGS.pad, REGS.ctrl));
    EXPECT_TRUE(File::before(REGS.oe_clr, REGS.ctrl));
    EXPECT_EQ(File::file[REGS.oe_clr], 1u << 1);
    EXPECT_EQ(File::file[REGS.ctrl], UART);
    (void)pad_after(0u, 5u | rp::PIN_SIO_OUT);
    EXPECT_EQ(File::file[REGS.oe_set], 1u << 1);
    EXPECT_EQ(File::file.count(REGS.oe_clr), 0u);
}

TEST(Rp2xxxPadWord, an_output_has_its_level_before_its_enable)
{
    uint32_t const output = 5u | rp::PIN_DRIVE | rp::PIN_SIO_OUT;
    (void)pad_after(0u, output | rp::PIN_SIO_HIGH);
    EXPECT_EQ(File::file[REGS.out_set], 1u << 1);
    EXPECT_EQ(File::file.count(REGS.out_clr), 0u);
    EXPECT_TRUE(File::before(REGS.out_set, REGS.oe_set));
    (void)pad_after(0u, output | rp::PIN_SIO_LOW);
    EXPECT_EQ(File::file[REGS.out_clr], 1u << 1);
    EXPECT_TRUE(File::before(REGS.out_clr, REGS.oe_set));
    (void)pad_after(0u, output);
    EXPECT_EQ(File::file.count(REGS.out_set) + File::file.count(REGS.out_clr), 0u) << "the latch is kept";
    EXPECT_TRUE(rp::pin_word_ok(output | rp::PIN_SIO_LOW));
    EXPECT_FALSE(rp::pin_word_ok(5u | rp::PIN_SIO_LOW)) << "a level for a pin that is no output";
    EXPECT_FALSE(rp::pin_word_ok(output | rp::PIN_SIO_LOW | rp::PIN_SIO_HIGH));
}

TEST(Rp2xxxPadWord, a_word_that_states_no_pad_takes_the_reset_settings)
{
    EXPECT_TRUE(rp::pin_word_ok(2u | rp::PIN_DRIVE));
    EXPECT_EQ(rp::pad_settings(2u | rp::PIN_DRIVE), 0x16u);
}

TEST(Rp2xxxPadWord, a_stated_pad_is_the_register_s_low_six_bits)
{
    uint32_t const pull_up_12ma_fast = rp::PIN_PAD | (0x39u << 10);
    EXPECT_TRUE(rp::pin_word_ok(2u | pull_up_12ma_fast));
    EXPECT_EQ(rp::pad_settings(2u | pull_up_12ma_fast), 0x39u);
    EXPECT_EQ(rp::pad_settings(2u | rp::PIN_PAD), 0u);
}

TEST(Rp2xxxPadWord, a_setting_the_word_does_not_arm_and_an_undefined_bit_are_refused)
{
    EXPECT_FALSE(rp::pin_word_ok(2u | (1u << 10)));
    EXPECT_FALSE(rp::pin_word_ok(2u | (1u << 20)));
    EXPECT_FALSE(rp::pin_word_ok(2u | (1u << 5)));
}
