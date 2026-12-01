// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Every port number a PINMUX holder can pass, against the parts' port lists: XMC4700/XMC4800 RM
// V1.3 Table 26-2 (P0 to P9, P14, P15) and RM0383 Table 1 (GPIOA to GPIOE, GPIOH).

#include "arch/arm/chip/stm32f411/pinmux.h"
#include "arch/arm/chip/xmc4800/pinmux.h"

#include <gtest/gtest.h>

#include <stdint.h>

TEST(PinmuxBound, xmc4800_admits_its_ports_alone)
{
    for (uint32_t port = 0u; port < 64u; port++)
    {
        bool const exists = port <= 9u or port == 14u or port == 15u;
        EXPECT_EQ(kickos::xmc::pinmux::port_present(port), exists) << "P" << port;
    }
}

TEST(PinmuxBound, stm32f411_admits_its_ports_alone)
{
    for (uint32_t port = 0u; port < 64u; port++)
    {
        bool const exists = port <= 4u or port == 7u;
        EXPECT_EQ(kickos::stm32f411::pinmux::port_present(port), exists) << "port " << port;
    }
}
