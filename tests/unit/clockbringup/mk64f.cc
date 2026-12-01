// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The MK64F's clock bring-up with each of its waits timing out in turn, and the retune's descent
// from PEE. The rate it returns must be the MCGOUTCLK that MCG_C1, C5 and C6 select (K64 RM 25.4),
// the console divisor the one UART0 needs at that rate, and every mode change one the MCG state
// diagram permits (RM Figure 25-2).

#include "arch/arm/chip/mk64f/clock_bringup.h"
#include "arch/arm/chip/mk64f/regs/uart.h"

#include "regfile.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    namespace rf = kickos::testfix::regfile;
    namespace mcg = kickos::mk64f::reg::mcg;
    namespace ct = kickos::mk64f::clocktree;

    constexpr uint32_t CLKDIV1 = 0x01140000u;
    constexpr uint32_t EXT_HZ = 50000000u;
    constexpr uint32_t IRC_SLOW_HZ = 32768u;

    // MCGOUTCLK: CLKS selects the FLL/PLL, the internal or the external reference; PLLS the PLL
    // over the FLL; IREFS the FLL's reference, x640 in the reset DCO range.
    uint32_t mcgoutclk()
    {
        uint32_t const c1 = rf::value(mcg::C1) & 0xFFu;
        uint32_t const c5 = rf::value(mcg::C5) & 0xFFu;
        uint32_t const c6 = rf::value(mcg::C6) & 0xFFu;
        uint32_t const clks = c1 >> 6;
        if (clks == 1u)
        {
            return IRC_SLOW_HZ;
        }
        if (clks == 2u)
        {
            return EXT_HZ;
        }
        if (clks != 0u)
        {
            return 0u;
        }
        if ((c6 & mcg::C6_PLLS) != 0u)
        {
            return EXT_HZ / ((c5 & 0x1Fu) + 1u) * ((c6 & 0x1Fu) + 24u);
        }
        if ((c1 & mcg::C1_IREFS_INT) != 0u)
        {
            return IRC_SLOW_HZ * 640u;
        }
        uint32_t const frdiv = (c1 >> 3) & 0x7u;
        uint32_t const divs[] = {32u, 64u, 128u, 256u, 512u, 1024u, 1280u, 1536u};
        return EXT_HZ / divs[frdiv] * 640u;
    }

    enum class Mode
    {
        FEI,
        FEE,
        FBI,
        FBE,
        PBE,
        PEE,
        BLPI,
        BLPE,
        NONE,
    };

    // The mode the programmed C1, C2 and C6 select (RM Table 25-3).
    Mode mode()
    {
        uint32_t const c1 = rf::value(mcg::C1) & 0xFFu;
        bool const lp = (rf::value(mcg::C2) & 0x02u) != 0u;
        bool const plls = (rf::value(mcg::C6) & mcg::C6_PLLS) != 0u;
        bool const irefs = (c1 & mcg::C1_IREFS_INT) != 0u;
        uint32_t const clks = c1 >> 6;
        if (clks == 0u)
        {
            if (plls)
            {
                if (irefs)
                {
                    return Mode::NONE;
                }
                return Mode::PEE;
            }
            if (irefs)
            {
                return Mode::FEI;
            }
            return Mode::FEE;
        }
        if (clks == 1u and irefs and not plls)
        {
            if (lp)
            {
                return Mode::BLPI;
            }
            return Mode::FBI;
        }
        if (clks == 2u and not irefs)
        {
            if (lp)
            {
                return Mode::BLPE;
            }
            if (plls)
            {
                return Mode::PBE;
            }
            return Mode::FBE;
        }
        return Mode::NONE;
    }

    // The arrows of RM Figure 25-2, each both ways.
    bool permitted(Mode a, Mode b)
    {
        struct Edge
        {
            Mode a;
            Mode b;
        };
        Edge const edges[] = {
            {Mode::FEI, Mode::FEE}, {Mode::FEI, Mode::FBI}, {Mode::FEI, Mode::FBE},
            {Mode::FEE, Mode::FBI}, {Mode::FEE, Mode::FBE}, {Mode::FBI, Mode::FBE},
            {Mode::FBI, Mode::BLPI}, {Mode::FBE, Mode::BLPE}, {Mode::FBE, Mode::PBE},
            {Mode::BLPE, Mode::PBE}, {Mode::PBE, Mode::PEE},
        };
        for (Edge const& e : edges)
        {
            if ((e.a == a and e.b == b) or (e.a == b and e.b == a))
            {
                return true;
            }
        }
        return false;
    }

    Mode g_mode = Mode::FEI;
    uint32_t g_refused = 0;

    // Before every access, so it sees the state each MCG write left.
    void track(uintptr_t)
    {
        Mode const now = mode();
        if (now != g_mode)
        {
            if (not permitted(g_mode, now))
            {
                g_refused++;
            }
            g_mode = now;
        }
    }

    // The register file at the MCG's reset values for C1 and C2, the transitions tracked.
    void reset_tracked()
    {
        rf::reset();
        rf::seed(mcg::C1, 0x04u);
        rf::seed(mcg::C2, 0x80u);
        g_mode = Mode::FEI;
        g_refused = 0;
        rf::on_access(track);
    }

    uint32_t refused_after_last_write()
    {
        track(0);
        return g_refused;
    }

    TEST(ClockBringupMk64f, every_wait_answered_lands_on_pee)
    {
        reset_tracked();
        EXPECT_EQ(ct::bring_up(CLKDIV1), ct::PEE_HZ);
        EXPECT_EQ(mcgoutclk(), ct::PEE_HZ);
        EXPECT_EQ(rf::value(kickos::mk64f::reg::sim::CLKDIV1), CLKDIV1);
        EXPECT_EQ(kickos::mk64f::reg::uart::baud_sbr(ct::PEE_HZ, 115200u), 65u);
        EXPECT_EQ(g_mode, Mode::PEE);
        EXPECT_EQ(refused_after_last_write(), 0u);
    }

    TEST(ClockBringupMk64f, the_retune_descends_from_pee_to_fei_through_pbe)
    {
        reset_tracked();
        ASSERT_EQ(ct::bring_up(CLKDIV1), ct::PEE_HZ);
        ct::mcg_to_fei();
        EXPECT_EQ(refused_after_last_write(), 0u);
        EXPECT_EQ(g_mode, Mode::FEI);
        EXPECT_EQ(mcgoutclk(), ct::FEI_HZ);
        EXPECT_EQ(rf::timeouts(), 0u);
    }

    TEST(ClockBringupMk64f, a_wait_that_times_out_lands_back_on_fei)
    {
        struct Case
        {
            uint8_t mask;
            uint8_t want;
            char const* what;
        };
        Case const cases[] = {
            {mcg::S_IREFST, 0u, "the external reference is never selected"},
            {mcg::S_CLKST_MASK, mcg::S_CLKST_EXT, "MCGOUTCLK never reaches the external clock"},
            {mcg::S_PLLST, mcg::S_PLLST, "the PLL is never the PLLS source"},
            {mcg::S_LOCK0, mcg::S_LOCK0, "the PLL never locks"},
            {mcg::S_CLKST_MASK, mcg::S_CLKST_PLL, "MCGOUTCLK never reaches the PLL"},
        };
        for (Case const& c : cases)
        {
            reset_tracked();
            rf::plant_timeout(mcg::S, c.mask, c.want);
            EXPECT_EQ(ct::bring_up(CLKDIV1), ct::FEI_HZ) << c.what;
            EXPECT_EQ(rf::timeouts(), 1u) << c.what;
            EXPECT_EQ(refused_after_last_write(), 0u) << c.what;
            EXPECT_EQ(g_mode, Mode::FEI) << c.what;
            EXPECT_EQ(mcgoutclk(), ct::FEI_HZ) << c.what;
            EXPECT_EQ(kickos::mk64f::reg::uart::baud_sbr(ct::FEI_HZ, 115200u), 11u) << c.what;
            EXPECT_EQ(kickos::mk64f::reg::uart::baud_brfa(ct::FEI_HZ, 115200u), 12u) << c.what;
        }
    }
}
