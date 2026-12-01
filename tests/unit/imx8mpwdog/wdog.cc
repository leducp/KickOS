// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The kernel disables the power-down counter of the Non-secure WDOGs at boot and never touches
// WDOG2's; a holder's enable disables it on any of the three.

#include "arch/arm64/chip/imx8mp/wdog.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    namespace mmap = kickos::imx8mp::mmap;
    namespace wdog = kickos::imx8mp::wdog;
}

TEST(Imx8mpWdog, TheBootLeavesTheTrustZoneWatchdogAlone)
{
    ASSERT_EQ(sizeof(wdog::AT_BOOT) / sizeof(wdog::AT_BOOT[0]), 2u);
    EXPECT_EQ(wdog::AT_BOOT[0], mmap::WDOG1_BASE);
    EXPECT_EQ(wdog::AT_BOOT[1], mmap::WDOG3_BASE);
}

TEST(Imx8mpWdog, AHoldersEnableReachesEachWatchdogByItsExactBase)
{
    EXPECT_TRUE(wdog::is_wdog(mmap::WDOG1_BASE));
    EXPECT_TRUE(wdog::is_wdog(mmap::WDOG2_BASE));
    EXPECT_TRUE(wdog::is_wdog(mmap::WDOG3_BASE));
    EXPECT_FALSE(wdog::is_wdog(mmap::WDOG1_BASE + wdog::WMCR));
    EXPECT_FALSE(wdog::is_wdog(mmap::UART2_BASE));
}
