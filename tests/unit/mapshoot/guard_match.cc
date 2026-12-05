// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The whole CR4 an x86_64 core runs, which ap_main requires to read back as the boot core's.

#include <kickos/arch/ring3.h>

#include <gtest/gtest.h>

using kickos::x86_64::cr4_owned;

namespace
{
    constexpr uint64_t TSD = 1ull << 2;
    constexpr uint64_t DE = 1ull << 3;
    constexpr uint64_t PAE = 1ull << 5;
    constexpr uint64_t MCE = 1ull << 6;
    constexpr uint64_t PGE = 1ull << 7;
    constexpr uint64_t PCE = 1ull << 8;
    constexpr uint64_t OSFXSR = 1ull << 9;
    constexpr uint64_t OSXMMEXCPT = 1ull << 10;
    constexpr uint64_t UMIP = 1ull << 11;
    constexpr uint64_t LA57 = 1ull << 12;
    constexpr uint64_t FSGSBASE = 1ull << 16;
    constexpr uint64_t OSXSAVE = 1ull << 18;
    constexpr uint64_t SMEP = 1ull << 20;
    constexpr uint64_t SMAP = 1ull << 21;

    constexpr uint64_t FP = OSFXSR | OSXMMEXCPT | OSXSAVE;
    // What an application processor holds when ring3_cpu_init runs: the trampoline's PAE and
    // fp_enable's bits, nothing else.
    constexpr uint64_t AP_FOUND = PAE | FP;
    constexpr uint64_t FIRMWARE_EXTRA = TSD | DE | MCE | PGE | PCE | UMIP | FSGSBASE;
}

TEST(Cr4Owned, AnApGetsTheBootCoreValueWhateverFirmwareLeftOnTheBootCore)
{
    uint64_t const offered = MCE | SMEP | SMAP;
    EXPECT_EQ(cr4_owned(AP_FOUND | FIRMWARE_EXTRA, offered), cr4_owned(AP_FOUND, offered));
}

TEST(Cr4Owned, NoFirmwareBitSurvives)
{
    EXPECT_EQ(cr4_owned(AP_FOUND | FIRMWARE_EXTRA, 0) & FIRMWARE_EXTRA, 0u);
}

TEST(Cr4Owned, MceSmepAndSmapFollowTheOfferNotTheFinding)
{
    EXPECT_EQ(cr4_owned(PAE, MCE | SMEP | SMAP) & (MCE | SMEP | SMAP), MCE | SMEP | SMAP);
    EXPECT_EQ(cr4_owned(PAE | MCE | SMEP | SMAP, 0) & (MCE | SMEP | SMAP), 0u);
    EXPECT_EQ(cr4_owned(PAE, SMEP) & (MCE | SMEP | SMAP), SMEP);
}

TEST(Cr4Owned, LongModeAndVectorStateBitsAreAlwaysSet)
{
    EXPECT_EQ(cr4_owned(0, 0), PAE | FP);
}

TEST(Cr4Owned, La57StaysAsFound)
{
    EXPECT_EQ(cr4_owned(AP_FOUND | LA57, 0) & LA57, LA57);
    EXPECT_EQ(cr4_owned(AP_FOUND, 0) & LA57, 0u);
}

TEST(Cr4Owned, AnOfferOutsideTheThreeBitsIsIgnored)
{
    EXPECT_EQ(cr4_owned(AP_FOUND, FSGSBASE | PGE), cr4_owned(AP_FOUND, 0));
}
