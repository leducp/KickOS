// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The K64F pin word carries a function and pad bits, and nothing that outlives or outreaches its holder.

#include "arch/arm/chip/mk64f/pinmux.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    namespace pm = kickos::mk64f::pinmux;
    namespace port = kickos::mk64f::reg::port;
}

TEST(K64fPinmux, AFunctionWithEveryPadBitPasses)
{
    EXPECT_EQ(pm::refusal((7u << port::PCR_MUX_SHIFT) | 0x77u), 0);
}

TEST(K64fPinmux, ALockAnInterruptSelectAndAnUndefinedBitAreRefused)
{
    EXPECT_EQ(pm::refusal(port::PCR_MUX_GPIO | port::PCR_LK), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(port::PCR_MUX_GPIO | (9u << 16u)), -KOS_EINVAL);
    EXPECT_EQ(pm::refusal(port::PCR_MUX_GPIO | (1u << 3)), -KOS_EINVAL);
}

TEST(K64fPinmux, APinKeepsItsTriggerAndItsFlagUnderANewWord)
{
    uint32_t const rise = 9u << port::PCR_IRQC_SHIFT;
    EXPECT_EQ(pm::merged(port::PCR_ISF | rise | 0x777u, 0x103u), rise | 0x103u);
}
