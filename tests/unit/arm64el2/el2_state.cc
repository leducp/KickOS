// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The values el2.cc writes under each layout HCR_EL2.E2H selects, and the registers it writes
// to hand a trap back to EL1. Expected values are written out from the fields of DDI 0487 M.b,
// not built from the header's own constants.

#include "arch/arm64/common/el2_state.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    namespace el2 = kickos::arm64::el2;

    constexpr uint64_t MMFR1_VH = 1ull << 8;
    // EL1h with D, A, I and F masked.
    constexpr uint64_t EL1H_MASKED = 0x3C5;
    // EL0t, N and C set, DIT, BTYPE 0b10.
    constexpr uint64_t EL0_PSTATE = 0xA1000800;
    constexpr uint64_t VBAR = 0xFFFFFF8040029000;
    // A trapped MSR or MRS, EC 0x18.
    constexpr uint64_t ESR_SYSREG = 0x62000000;
}

TEST(Arm64El2, E2hFollowsVheAlone)
{
    EXPECT_FALSE(el2::e2h_of(0));
    EXPECT_FALSE(el2::e2h_of(~(0xFull << 8)));
    EXPECT_TRUE(el2::e2h_of(MMFR1_VH));
    EXPECT_EQ(el2::hcr_of(false, 0), 1ull << 31);
    EXPECT_EQ(el2::hcr_of(true, 0), (1ull << 34) | (1ull << 31));
    EXPECT_EQ(el2::hcr_of(true, 3ull << 40), (3ull << 40) | (1ull << 34) | (1ull << 31));
}

TEST(Arm64El2, Sctlr2HasTheMmuOffAndItsRes1BitsSet)
{
    EXPECT_EQ(el2::SCTLR_EL2_OFF, 0x30C50830u);
}

TEST(Arm64El2, CptrWithE2hClearKeepsItsRes1BitsAndTrapsOnlyWhatIsAbsent)
{
    EXPECT_EQ(el2::cptr_of(false, false, false), 0x33FFu);
    EXPECT_EQ(el2::cptr_of(false, true, false), 0x32FFu);
    EXPECT_EQ(el2::cptr_of(false, false, true), 0x23FFu);
    EXPECT_EQ(el2::cptr_of(false, true, true), 0x22FFu);
}

TEST(Arm64El2, CptrWithE2hSetEnablesFpAndWhatTheCoreHas)
{
    EXPECT_EQ(el2::cptr_of(true, false, false), 0x00300000u);
    EXPECT_EQ(el2::cptr_of(true, true, false), 0x00330000u);
    EXPECT_EQ(el2::cptr_of(true, false, true), 0x03300000u);
    EXPECT_EQ(el2::cptr_of(true, true, true), 0x03330000u);
}

TEST(Arm64El2, CnthctlEnablesMoveWithE2h)
{
    EXPECT_EQ(el2::cnthctl_of(false), 0x003u);
    EXPECT_EQ(el2::cnthctl_of(true), 0xC00u);
}

TEST(Arm64El2, ATrapFromEl0IsHandedToEl1AsAnUnknownReasonAtItsOwnAddress)
{
    el2::Reflect const to = el2::reflect_of(ESR_SYSREG, 0x401081A4, EL0_PSTATE, VBAR);
    EXPECT_EQ(to.elr_el1, 0x401081A4u);
    EXPECT_EQ(to.spsr_el1, EL0_PSTATE);
    EXPECT_EQ(to.esr_el1, 0x02000000u); // EC 0, IL set, ISS 0
    EXPECT_EQ(to.elr_el2, VBAR + 0x400);
    EXPECT_EQ(to.spsr_el2, EL1H_MASKED);
}

TEST(Arm64El2, TheEl1SlotFollowsWhereTheTrapCameFrom)
{
    EXPECT_EQ(el2::reflect_of(ESR_SYSREG, 0, 0x0, VBAR).elr_el2, VBAR + 0x400);  // EL0t
    EXPECT_EQ(el2::reflect_of(ESR_SYSREG, 0, 0x10, VBAR).elr_el2, VBAR + 0x600); // AArch32 User
    EXPECT_EQ(el2::reflect_of(ESR_SYSREG, 0, 0x4, VBAR).elr_el2, VBAR + 0x000);  // EL1t
    EXPECT_EQ(el2::reflect_of(ESR_SYSREG, 0, 0x5, VBAR).elr_el2, VBAR + 0x200);  // EL1h
    EXPECT_EQ(el2::reflect_of(ESR_SYSREG, 0, 0x3C5, VBAR).spsr_el1, 0x3C5u);
    EXPECT_EQ(el2::reflect_of(ESR_SYSREG, 0, 0x3C5, VBAR).spsr_el2, EL1H_MASKED);
}

TEST(Arm64El2, AnExecutedHvcIsNamedAtItsOwnAddress)
{
    EXPECT_EQ(el2::reflect_of(0x5A000000, 0x1004, 0x5, VBAR).elr_el1, 0x1000u); // EC 0x16, HVC
    EXPECT_EQ(el2::reflect_of(0x5E000000, 0x1004, 0x5, VBAR).elr_el1, 0x1004u); // EC 0x17, SMC
    EXPECT_EQ(el2::reflect_of(0x26000000, 0x1004, 0x0, VBAR).elr_el1, 0x1004u); // EC 0x09, PAuth
    EXPECT_EQ(el2::reflect_of(0x5A000000, 0x1004, 0x5, VBAR).esr_el1, 0x02000000u);
}
