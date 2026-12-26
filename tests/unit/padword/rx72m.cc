// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RX72M's pin word. The addresses are the UM's (R01UH0804EJ0120 Rev.1.20, 22.3.4 to 22.3.9 and
// 23.2).

#define KICKOS_CHIP_MMAP_H
#include <stdint.h>
namespace kickos::rx::mmap
{
    constexpr uintptr_t PORT = 0x0008C000u;
    constexpr uintptr_t MPC = 0x0008C100u;
}

#include "arch/rx/chip/rx72m/pinmux.h"

#include "fake_file.h"

#include <gtest/gtest.h>

namespace
{
    namespace pm = kickos::rx::pinmux;
    using File = FakeFile<uint8_t>;

    // P20 with PSEL 15 as a peripheral: what the RIIC1 row's SDA states.
    constexpr uint32_t SDA1 = 0x30Fu;
    constexpr uintptr_t PORT2_PMR = 0x0008C062u;
    constexpr uintptr_t PORT2_ODR0 = 0x0008C084u;
    constexpr uintptr_t PORT2_PCR = 0x0008C0C2u;
    constexpr uintptr_t PORT2_DSCR = 0x0008C0E2u;
    constexpr uintptr_t PORT2_DSCR2 = 0x0008C12Au;
    constexpr uintptr_t P20PFS = 0x0008C150u;

    int g_unlocks = 0;
    bool g_open = false;

    void unlock(bool on)
    {
        g_open = on;
        if (on)
        {
            g_unlocks++;
        }
    }

    void write(uint32_t port, uint32_t pin, uint32_t word)
    {
        ASSERT_EQ(pm::refusal(port, pin, word), 0);
        pm::write<File::at, unlock>(port, pin, word);
    }

    class Rx72mPadWord : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            File::clear();
            g_unlocks = 0;
        }
    };
}

TEST_F(Rx72mPadWord, a_word_that_states_no_pad_puts_it_back_at_reset)
{
    for (uintptr_t const reg : {PORT2_PMR, PORT2_ODR0, PORT2_PCR, PORT2_DSCR, PORT2_DSCR2})
    {
        File::file[reg] = 0xFFu;
    }
    write(2u, 0u, SDA1);
    EXPECT_EQ(File::file[PORT2_ODR0], 0xFEu);
    EXPECT_EQ(File::file[PORT2_PCR], 0xFEu);
    EXPECT_EQ(File::file[PORT2_DSCR], 0xFEu);
    EXPECT_EQ(File::file[PORT2_DSCR2], 0xFEu);
    EXPECT_EQ(File::file[P20PFS], 0x0Fu);
    EXPECT_EQ(File::file[PORT2_PMR], 0xFFu);
    EXPECT_EQ(g_unlocks, 1);
    EXPECT_FALSE(g_open);
}

TEST_F(Rx72mPadWord, each_setting_reaches_its_register_alone)
{
    write(2u, 0u, SDA1 | pm::PULL_UP);
    EXPECT_EQ(File::file[PORT2_PCR], 1u);
    EXPECT_EQ(File::file[PORT2_ODR0] | File::file[PORT2_DSCR] | File::file[PORT2_DSCR2], 0u);
    write(2u, 0u, SDA1 | pm::OPEN_DRAIN);
    EXPECT_EQ(File::file[PORT2_ODR0], 1u);
    EXPECT_EQ(File::file[PORT2_PCR], 0u);
    write(2u, 0u, SDA1 | (1u << 12));
    EXPECT_EQ(File::file[PORT2_DSCR], 1u);
    EXPECT_EQ(File::file[PORT2_DSCR2], 0u);
    write(2u, 0u, SDA1 | (2u << 12));
    EXPECT_EQ(File::file[PORT2_DSCR], 0u);
    EXPECT_EQ(File::file[PORT2_DSCR2], 1u);
}

TEST_F(Rx72mPadWord, the_open_drain_has_two_bits_a_pin_and_a_register_for_the_upper_four)
{
    write(2u, 3u, pm::OPEN_DRAIN);
    EXPECT_EQ(File::file[PORT2_ODR0], 1u << 6);
    write(2u, 6u, pm::OPEN_DRAIN);
    EXPECT_EQ(File::file[PORT2_ODR0 + 1u], 1u << 4);
}

TEST_F(Rx72mPadWord, pe1_alone_has_the_p_channel_drain)
{
    write(0xEu, 1u, pm::P_OPEN_DRAIN);
    EXPECT_EQ(File::file[0x0008C09Cu], 1u << 3);
    write(0xEu, 1u, pm::OPEN_DRAIN);
    EXPECT_EQ(File::file[0x0008C09Cu], 1u << 2);
    EXPECT_EQ(pm::refusal(0xEu, 1u, pm::OPEN_DRAIN | pm::P_OPEN_DRAIN), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(0xEu, 2u, pm::P_OPEN_DRAIN), -KOS_EINVAL);
}

TEST_F(Rx72mPadWord, a_register_the_port_lacks_is_left_alone)
{
    // Port 3 has no DSCR, and port 4 neither DSCR nor DSCR2.
    write(3u, 0u, SDA1);
    EXPECT_EQ(File::file.count(0x0008C0E3u), 0u);
    EXPECT_EQ(File::file.count(0x0008C12Bu), 1u);
    write(4u, 0u, 0u);
    EXPECT_EQ(File::file.count(0x0008C0E4u) + File::file.count(0x0008C12Cu), 0u);
    EXPECT_EQ(pm::refusal(4u, 0u, 2u << 12), -KOS_EINVAL);
}

TEST_F(Rx72mPadWord, a_drive_the_pad_does_not_have_is_refused)
{
    constexpr uint32_t HIGH = 1u << 12;
    constexpr uint32_t HIGH_SPEED = 2u << 12;
    // P40 and P36 are fixed at normal, P35 is an input, P86 and PF0 are fixed at high, P20 and P80
    // switch (Table 22.2).
    EXPECT_EQ(pm::refusal(4u, 0u, HIGH), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(4u, 7u, HIGH), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(3u, 6u, HIGH), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(3u, 5u, HIGH), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(8u, 6u, HIGH), 0);
    EXPECT_EQ(pm::refusal(8u, 6u, HIGH_SPEED), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(15u, 0u, HIGH), 0);
    EXPECT_EQ(pm::refusal(15u, 0u, HIGH_SPEED), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(18u, 3u, HIGH_SPEED), -KOS_EINVAL) << "PJ3";
    EXPECT_EQ(pm::refusal(2u, 0u, HIGH_SPEED), 0);
    EXPECT_EQ(pm::refusal(8u, 0u, HIGH_SPEED), 0);
}

TEST_F(Rx72mPadWord, a_word_without_bit_9_keeps_the_function_select)
{
    File::file[P20PFS] = 0x40u;
    write(2u, 0u, pm::PULL_UP);
    EXPECT_EQ(File::file[P20PFS], 0x40u);
    EXPECT_EQ(g_unlocks, 0);
}

TEST_F(Rx72mPadWord, a_function_leaves_the_interrupt_input_as_it_is_and_no_word_sets_it)
{
    File::file[P20PFS] = 0x4Au;
    write(2u, 0u, pm::PFS_EN | 0x0Bu);
    EXPECT_EQ(File::file[P20PFS], 0x4Bu);
    EXPECT_EQ(pm::refusal(2u, 0u, pm::PFS_EN | pm::PFS_ISEL), -KOS_EINVAL);
}

TEST_F(Rx72mPadWord, the_pad_is_set_while_the_pin_is_off_its_function)
{
    write(2u, 0u, SDA1 | pm::OPEN_DRAIN);
    EXPECT_TRUE(File::before(PORT2_PMR, PORT2_ODR0));
    EXPECT_TRUE(File::before(PORT2_ODR0, P20PFS));
    EXPECT_EQ(File::file[PORT2_PMR], 1u);
}

TEST_F(Rx72mPadWord, a_bit_the_chip_does_not_define_is_refused)
{
    EXPECT_EQ(pm::refusal(2u, 0u, SDA1 | (3u << 12)), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(2u, 0u, SDA1 | (1u << 7)), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(2u, 0u, SDA1 | (1u << 15)), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(2u, 0u, pm::PMR), -KOS_EINVAL);
}
