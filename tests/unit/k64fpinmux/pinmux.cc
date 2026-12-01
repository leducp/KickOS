// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A task may lock a pin it holds, never the diagnostic LED's, which the terminal panic re-muxes.

#include "arch/arm/chip/mk64f/pinmux.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    namespace pm = kickos::mk64f::pinmux;
    namespace port = kickos::mk64f::reg::port;

    // frdmk64f: the red LED on PTB22, the k64dspi SCK on PTD1 (platform/mk64f/frdmk64f.yaml).
    constexpr uint32_t PORTB = 1u;
    constexpr uint32_t PORTD = 3u;
    constexpr uint32_t LED_PIN = 22u;
    constexpr uint32_t ALT2 = 2u << port::PCR_MUX_SHIFT;

    int refusal(uint32_t p, uint32_t pin, uint32_t func)
    {
        return pm::refusal(p, pin, func, PORTB, LED_PIN);
    }
}

TEST(K64fPinmux, ALockOnTheLedPinIsRefused)
{
    EXPECT_EQ(refusal(PORTB, LED_PIN, port::PCR_MUX_GPIO | port::PCR_LK), -KOS_EINVAL);
    EXPECT_EQ(refusal(PORTB, LED_PIN, port::PCR_MUX_GPIO), 0);
}

TEST(K64fPinmux, ALockOnAnOrdinaryPinIsTheTasksChoice)
{
    EXPECT_EQ(refusal(PORTD, 1u, ALT2 | port::PCR_LK), 0);
    EXPECT_EQ(refusal(PORTB, LED_PIN + 1u, port::PCR_MUX_GPIO | port::PCR_LK), 0);
    EXPECT_EQ(refusal(PORTD, LED_PIN, port::PCR_MUX_GPIO | port::PCR_LK), 0);
}

TEST(K64fPinmux, APinOutsideThePortsIsRefused)
{
    EXPECT_EQ(refusal(5u, 0u, port::PCR_MUX_GPIO), -KOS_EINVAL);
    EXPECT_EQ(refusal(0u, 32u, port::PCR_MUX_GPIO), -KOS_EINVAL);
}
