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

namespace
{
    namespace pm = kickos::xmc::pinmux;
    using File = FakeFile<uint32_t>;

    constexpr uintptr_t P1_IOCR4 = 0x48028114u;
    constexpr uintptr_t P1_PDR0 = 0x48028140u;
    constexpr uintptr_t P1_PDR1 = 0x48028144u;
    constexpr uint32_t ALT2 = 0x12u;

    class Xmc4800PadWord : public ::testing::Test
    {
      protected:
        void SetUp() override { File::clear(); }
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

TEST_F(Xmc4800PadWord, an_analog_port_has_no_driver_to_set)
{
    EXPECT_EQ(pm::refusal(14u, 0x02u), 0);
    pm::write<File::at>(14u, 0u, 0x02u);
    EXPECT_EQ(File::file.size(), 1u);
    EXPECT_EQ(pm::refusal(14u, pm::PD_ARM), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(1u, 1u << 5), -KOS_EINVAL) << "a driver code the word does not arm";
    EXPECT_EQ(pm::refusal(1u, 1u << 9), -KOS_EINVAL);
}
