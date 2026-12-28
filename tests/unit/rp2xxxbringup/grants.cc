// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One part's arch/arm/chip/<part>/grants.h against the numbers of its datasheet: RP-008371-DS-1 2.2 and
// 2.14.3 for the RP2040, RP-008373-DS-2 2.2 and Table 535 for the RP2350.

#include "grants.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    using kickos::rp2xxx::grant_reset;
    using kickos::rp2xxx::part::GRANTS;

#if defined(PART_RP2040)
    constexpr kickos::rp2xxx::GrantReset EXPECTED[] = {
        {0x40034000u, 1u << 22}, {0x40038000u, 1u << 23}, {0x4003C000u, 1u << 16}, {0x40040000u, 1u << 17}};
#elif defined(PART_RP2350)
    constexpr kickos::rp2xxx::GrantReset EXPECTED[] = {
        {0x40070000u, 1u << 26}, {0x40078000u, 1u << 27}, {0x40080000u, 1u << 18}, {0x40088000u, 1u << 19}};
#endif
}

TEST(Rp2xxxGrants, EachBlockHasItsOwnResetBit)
{
    for (kickos::rp2xxx::GrantReset const& block : EXPECTED)
    {
        EXPECT_EQ(grant_reset(GRANTS, 0u, block.base), block.reset) << std::hex << block.base;
        EXPECT_EQ(grant_reset(GRANTS, block.base, block.base), 0u) << std::hex << block.base;
    }
    EXPECT_EQ(sizeof(GRANTS), sizeof(EXPECTED));
}
