// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SAM3X8E's pin word. The offsets are the datasheet's (Atmel-11057, 31.7).

#include "arch/arm/chip/sam3x8e/pinmux.h"

#include "fake_file.h"

#include <gtest/gtest.h>

namespace
{
    namespace pm = kickos::sam3x8e::pinmux;
    using File = FakeFile<uint32_t>;

    constexpr uintptr_t PORT = 0x400E0E00u;
    constexpr uint32_t PIN9 = 1u << 9;

    class Sam3x8ePadWord : public ::testing::Test
    {
      protected:
        void SetUp() override { File::clear(); }

        void write(uint32_t word)
        {
            File::clear();
            ASSERT_EQ(pm::refusal(word), 0);
            pm::write<File::at>(PORT, 9u, word);
        }
    };
}

TEST_F(Sam3x8ePadWord, a_word_that_states_no_pad_is_a_pushed_pin_with_its_pull_up)
{
    write(pm::PERIPH_A);
    EXPECT_EQ(File::file[PORT + 0x54u], PIN9) << "MDDR";
    EXPECT_EQ(File::file[PORT + 0x64u], PIN9) << "PUER";
    EXPECT_EQ(File::file[PORT + 0x04u], PIN9) << "PDR";
    EXPECT_EQ(File::file.count(PORT + 0x50u) + File::file.count(PORT + 0x60u), 0u);
}

TEST_F(Sam3x8ePadWord, the_open_drain_and_the_pull_are_set_ahead_of_the_function)
{
    write(pm::PERIPH_B | pm::OPEN_DRAIN | pm::PULL_OFF);
    EXPECT_EQ(File::file[PORT + 0x50u], PIN9) << "MDER";
    EXPECT_EQ(File::file[PORT + 0x60u], PIN9) << "PUDR";
    EXPECT_EQ(File::file[PORT + 0x70u], PIN9) << "ABSR";
    EXPECT_TRUE(File::before(PORT + 0x50u, PORT + 0x04u));
}

TEST_F(Sam3x8ePadWord, a_gpio_takes_a_direction)
{
    write(pm::GPIO_OUT | pm::OPEN_DRAIN);
    EXPECT_EQ(File::file[PORT + 0x10u], PIN9);
    write(pm::GPIO_IN);
    EXPECT_EQ(File::file[PORT + 0x14u], PIN9);
    EXPECT_EQ(File::file.count(PORT + 0x10u), 0u);
    EXPECT_EQ(pm::refusal(1u << 1), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(1u << 7), -KOS_EINVAL);
}
