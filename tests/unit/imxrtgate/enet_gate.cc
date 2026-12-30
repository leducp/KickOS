// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The clocks of the ENET and the reset of its PHY (arch/arm/chip/imxrt1062/enet_gate.h), over a register file whose
// hook applies the SET and CLR addresses. The addresses and bits are written out, from IMXRT1060RM Rev. 3: 11.3.2, 11.3.28,
// 12.6.1, 14.7.5, 14.7.22 and 14.8.14.

#include "arch/arm/chip/imxrt1062/enet_gate.h"

#include "../clockbringup/regfile.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    namespace gate = kickos::imxrt1062::enet_gate;
    namespace rf = kickos::testfix::regfile;

    constexpr uintptr_t CBCDR = 0x400FC014u;
    constexpr uintptr_t CCGR0 = 0x400FC068u;
    constexpr uintptr_t CCGR1 = 0x400FC06Cu;
    constexpr uintptr_t CCGR2 = 0x400FC070u;
    constexpr uintptr_t PLL = 0x400D80E0u;
    constexpr uintptr_t PLL_SET = 0x400D80E4u;
    constexpr uintptr_t PLL_CLR = 0x400D80E8u;
    constexpr uintptr_t GPR1 = 0x400AC004u;
    constexpr uintptr_t GPR27 = 0x400AC06Cu;
    constexpr uintptr_t DR = 0x401BC000u;
    constexpr uintptr_t GDIR = 0x401BC004u;
    constexpr uintptr_t DR_SET = 0x401BC084u;
    constexpr uintptr_t DR_CLEAR = 0x401BC088u;
    constexpr uintptr_t MUX_B0_14 = 0x401F8174u;
    constexpr uintptr_t MUX_B1_10 = 0x401F81A4u;
    constexpr uintptr_t PAD_B1_10 = 0x401F8394u;
    constexpr uintptr_t RMII_SELECT = 0x401F842Cu;

    constexpr uintptr_t MAC0 = 0x401F4620u;
    constexpr uintptr_t MAC1 = 0x401F4630u;
    constexpr uintptr_t PALR = 0x402D80E4u;
    constexpr uintptr_t PAUR = 0x402D80E8u;

    constexpr uint32_t LOCK = 1u << 31;
    constexpr uint32_t BYPASS = 1u << 16;
    constexpr uint32_t RUNS = LOCK | 1u << 21 | 1u << 13 | 1u; // both outputs on, 50 MHz
    constexpr uint32_t PLL_RESET = 0x00011001u;
    constexpr uint32_t PHY = 14u;
    constexpr uint32_t PHY_BIT = 1u << PHY;

    uint32_t g_unlocked_out = 0; // accesses with the PLL out of its bypass and not locked
    uint32_t g_clock_early = 0;  // and with the pad's clock on from a PLL that does not run

    void alias(uintptr_t at, uintptr_t set, uintptr_t clear)
    {
        rf::seed(at, (rf::value(at) | rf::value(set)) & ~rf::value(clear));
        rf::seed(set, 0u);
        rf::seed(clear, 0u);
    }

    void settle(uintptr_t)
    {
        alias(PLL, PLL_SET, PLL_CLR);
        alias(DR, DR_SET, DR_CLEAR);
        uint32_t const pll = rf::value(PLL);
        if ((pll & (BYPASS | LOCK)) == 0u)
        {
            g_unlocked_out++;
        }
        if ((rf::value(GPR1) & 1u << 17) != 0u and pll != RUNS)
        {
            g_clock_early++;
        }
    }

    class ImxrtEnetGate : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            rf::reset();
            rf::seed(PLL, PLL_RESET);
            rf::seed(CBCDR, 0x000A8200u); // as the boot ROM leaves it (Table 9-7)
            rf::seed(GPR1, 0x0040E000u);
            rf::seed(GPR27, 0xFFFFFFFFu);
            rf::seed(GDIR, 1u << 3); // the LED's
            rf::seed(DR, PHY_BIT | 1u << 3);
            rf::on_access(settle);
            g_unlocked_out = 0;
            g_clock_early = 0;
        }

        void TearDown() override { rf::on_access(nullptr); }
    };
}

TEST_F(ImxrtEnetGate, the_boot_runs_the_pll_and_holds_the_phy_in_reset)
{
    gate::boot<rf::word>(PHY);
    settle(0u);
    EXPECT_EQ(rf::value(PLL), RUNS);
    EXPECT_EQ(g_unlocked_out, 0u);
    EXPECT_EQ(rf::value(GPR1), 0x0042C000u) << "the ENET's clock goes out, and nothing else changes";
    EXPECT_EQ(g_clock_early, 0u);
    EXPECT_EQ(rf::value(CCGR0), 3u << 30);
    EXPECT_EQ(rf::value(GPR27), ~PHY_BIT) << "the pin is GPIO2's";
    EXPECT_EQ(rf::value(GDIR), PHY_BIT | 1u << 3);
    EXPECT_EQ(rf::value(DR), 1u << 3) << "low, and the LED as it was";
    EXPECT_EQ(rf::value(MUX_B0_14), 5u);
}

// The PHY resets with its clock there (DP83825I, SNLS638A, 6.6, note 1), so the boot gives it the clock and not the open.
TEST_F(ImxrtEnetGate, the_phy_has_its_clock_while_it_is_held_in_reset)
{
    gate::boot<rf::word>(PHY);
    settle(0u);
    EXPECT_EQ(rf::value(DR) & PHY_BIT, 0u);
    EXPECT_EQ(rf::value(MUX_B1_10), 0x16u) << "ENET_REF_CLK, which the block takes back in";
    EXPECT_EQ(rf::value(PAD_B1_10), 0x10F1u);
    EXPECT_EQ(rf::value(RMII_SELECT), 1u);
    EXPECT_EQ(rf::value(CCGR1), 3u << 10);
}

TEST_F(ImxrtEnetGate, the_boot_gives_the_enet_the_address_in_the_fuses)
{
    rf::seed(MAC0, 0xE5010203u);
    rf::seed(MAC1, 0xABCD04E9u); // the second ENET's above it
    static uint32_t gated = 0;
    gated = 0;
    rf::on_access([](uintptr_t at) {
        settle(at);
        gated += static_cast<uint32_t>((at == MAC0 or at == MAC1) and rf::value(CCGR2) != 3u << 12);
        gated += static_cast<uint32_t>((at == PALR or at == PAUR) and rf::value(CCGR1) != 3u << 10);
    });
    gate::boot<rf::word>(PHY);
    EXPECT_EQ(rf::value(PALR), 0x04E9E501u) << "04:e9:e5:01:02:03, its first byte on top";
    EXPECT_EQ(rf::value(PAUR), 0x02030000u);
    EXPECT_EQ(gated, 0u) << "each block has its clock as it is reached";
}

TEST_F(ImxrtEnetGate, blank_fuses_leave_the_enet_with_no_address)
{
    gate::boot<rf::word>(PHY);
    EXPECT_EQ(rf::value(PALR), 0u);
    EXPECT_EQ(rf::value(PAUR), 0u);
}

TEST_F(ImxrtEnetGate, the_first_open_lets_the_phy_go_and_the_next_changes_nothing)
{
    gate::boot<rf::word>(PHY);
    ASSERT_EQ(gate::enable<rf::word>(PHY), 0);
    settle(0u);
    EXPECT_EQ(rf::value(CCGR1), 3u << 10);
    EXPECT_EQ(rf::value(DR), PHY_BIT | 1u << 3);
    EXPECT_EQ(rf::value(PLL), RUNS);
    uint32_t const gpr1 = rf::value(GPR1);

    uint32_t low = 0;
    static uint32_t* lows = nullptr;
    lows = &low;
    rf::on_access([](uintptr_t at) {
        settle(at);
        *lows += static_cast<uint32_t>((rf::value(DR) & PHY_BIT) == 0u);
    });
    ASSERT_EQ(gate::enable<rf::word>(PHY), 0) << "a driver restarted";
    settle(0u);
    EXPECT_EQ(low, 0u) << "the PHY keeps its link";
    EXPECT_EQ(rf::value(PLL), RUNS);
    EXPECT_EQ(rf::value(GPR1), gpr1);
    EXPECT_EQ(rf::value(CCGR1), 3u << 10);
}

TEST_F(ImxrtEnetGate, a_pll_that_does_not_lock_is_told_and_the_phy_stays_in_reset)
{
    rf::plant_timeout(PLL, LOCK);
    gate::boot<rf::word>(PHY);
    EXPECT_EQ(gate::enable<rf::word>(PHY), -KOS_EIO);
    settle(0u);
    EXPECT_EQ(rf::value(DR) & PHY_BIT, 0u);
    EXPECT_NE(rf::value(PLL) & BYPASS, 0u);
    EXPECT_EQ(rf::value(GPR1) & 1u << 17, 0u) << "and no clock goes out";
}

TEST_F(ImxrtEnetGate, an_image_that_gives_the_port_no_memory_leaves_the_phy_alone)
{
    EXPECT_EQ(gate::enable<rf::word>(PHY), 0) << "the open says what is missing";
    settle(0u);
    EXPECT_EQ(rf::value(PLL), PLL_RESET);
    EXPECT_FALSE(rf::touched(DR_SET));
}

TEST_F(ImxrtEnetGate, its_clock_is_the_core_s_by_the_divider_in_force)
{
    EXPECT_EQ(gate::clock_hz<rf::word>(396000000u), 132000000u);
    rf::seed(CBCDR, 0x000A8300u);
    EXPECT_EQ(gate::clock_hz<rf::word>(396000000u), 99000000u);
}
