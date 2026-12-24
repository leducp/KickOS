// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RP2xxx clock bring-up, built once per part against its own family_map.h and regs/, with
// each of its waits timing out in turn, and entered with the clocks the last boot left. clk_sys must
// be the PLL the dividers program or the fallback the part stays on, the console's divisors the ones
// for the clock clk_peri runs, and clk_peri_hz its own rate or 0.

#include "arch/arm/chip/rp2xxx/clock_bringup.h"
#include "regs/uart.h"

#include "regfile.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    namespace rf = kickos::testfix::regfile;
    namespace reg = kickos::rp2xxx::reg;
    namespace ct = kickos::rp2xxx::clocktree;

    constexpr uint32_t XOSC_HZ = 12000000u;
    constexpr uint32_t BAUD = 115200u;

    // REFDIV, FBDIV and the two post-dividers (DS 2.18.2 / 8.6.2).
    uint32_t pll_sys_hz()
    {
        uint32_t const refdiv = rf::value(reg::pll::CS) & 0x3Fu;
        uint32_t const fbdiv = rf::value(reg::pll::FBDIV_INT) & 0xFFFu;
        uint32_t const prim = rf::value(reg::pll::PRIM);
        uint32_t const post = ((prim >> 16) & 0x7u) * ((prim >> 12) & 0x7u);
        if (refdiv == 0u or post == 0u)
        {
            return 0u;
        }
        return XOSC_HZ / refdiv * fbdiv / post;
    }

    void power_on()
    {
        rf::reset();
        rf::seed(reg::clocks::CLK_REF_CTRL + 0x4u, 1u << 16); // CLK_REF_DIV, read by the RP2350
    }

    constexpr uint32_t CLK_SYS_SRC_MASK = 0x1u;
    constexpr uint32_t CLK_SYS_AUXSRC_ROSC = 0x2u << 5;

    // clk_sys as the boot ROM leaves it: on clk_ref, or on the RP2350 on the ROSC through the aux
    // mux (DS 8.1.1).
    uint32_t boot_rom_clk_sys_ctrl()
    {
        if (reg::clocks::CLK_SYS_NO_PLL_HZ == reg::clocks::ROSC_NOMINAL_HZ)
        {
            return CLK_SYS_AUXSRC_ROSC | reg::clocks::CLK_SYS_SRC_AUX;
        }
        return reg::clocks::CLK_SYS_SRC_REF;
    }

    bool g_core_stopped;

    // SELECTED follows the glitchless mux, and the core stops where PLL_SYS is reset with clk_sys
    // on it.
    void clk_sys_mux(uintptr_t address)
    {
        uint32_t const ctrl = rf::value(reg::clocks::CLK_SYS_CTRL);
        bool const on_aux = (ctrl & CLK_SYS_SRC_MASK) == reg::clocks::CLK_SYS_SRC_AUX;
        uint32_t selected = reg::clocks::CLK_SYS_SELECTED_REF;
        if (on_aux)
        {
            selected = reg::clocks::CLK_SYS_SELECTED_AUX;
        }
        rf::seed(reg::clocks::CLK_SYS_SELECTED, selected);
        if (address == reg::resets::RESET + kickos::rp2xxx::ATOMIC_SET and on_aux
            and (ctrl & reg::clocks::CLK_SYS_AUXSRC_MASK) == reg::clocks::CLK_SYS_AUXSRC_PLL)
        {
            g_core_stopped = true;
        }
    }

    // An entry without a chip reset: CLOCKS as the last boot left them, clk_sys on PLL_SYS.
    void enter_again()
    {
        power_on();
        g_core_stopped = false;
        rf::on_access(clk_sys_mux);
        (void)ct::bring_up();
        ASSERT_TRUE(ct::console_clk_on_pll());
        ASSERT_FALSE(g_core_stopped) << "the first boot reset PLL_SYS under the core";
    }

    TEST(ClockBringupRp2xxx, every_wait_answered_lands_on_pll_sys)
    {
        power_on();
        uint32_t const clk_sys = ct::bring_up();
        EXPECT_EQ(clk_sys, reg::clocks::CLK_SYS_HZ);
        EXPECT_EQ(pll_sys_hz(), clk_sys);
        EXPECT_EQ(rf::value(reg::clocks::CLK_SYS_CTRL),
                  reg::clocks::CLK_SYS_AUXSRC_PLL | reg::clocks::CLK_SYS_SRC_AUX);
        EXPECT_EQ(rf::value(reg::clocks::CLK_PERI_CTRL), reg::clocks::CLK_PERI_ENABLE_CLK_SYS);
        EXPECT_TRUE(ct::console_clk_on_pll());
        EXPECT_EQ(ct::clk_peri_hz(), clk_sys);
        EXPECT_EQ(reg::uart::IBRD_PLL, kickos::rp2xxx::pl011_ibrd(clk_sys, BAUD));
        EXPECT_EQ(reg::uart::FBRD_PLL, kickos::rp2xxx::pl011_fbrd(clk_sys, BAUD));
    }

    TEST(ClockBringupRp2xxx, a_pll_that_never_locks_leaves_clk_sys_and_clk_peri_off_it)
    {
        power_on();
        rf::seed(reg::clocks::CLK_SYS_CTRL, boot_rom_clk_sys_ctrl());
        rf::on_access(clk_sys_mux);
        rf::plant_timeout(reg::pll::CS, reg::pll::CS_LOCK);
        uint32_t const clk_sys = ct::bring_up();
        EXPECT_EQ(rf::timeouts(), 1u);
        EXPECT_EQ(clk_sys, reg::clocks::CLK_SYS_NO_PLL_HZ);
        EXPECT_EQ(rf::value(reg::clocks::CLK_SYS_CTRL), boot_rom_clk_sys_ctrl()) << "clk_sys was switched";
        EXPECT_EQ(rf::value(reg::clocks::CLK_PERI_CTRL), reg::clocks::CLK_PERI_ENABLE_XOSC);
        EXPECT_FALSE(ct::console_clk_on_pll());
        EXPECT_EQ(ct::clk_peri_hz(), XOSC_HZ);
        EXPECT_EQ(reg::uart::IBRD_115200, kickos::rp2xxx::pl011_ibrd(XOSC_HZ, BAUD));
        EXPECT_EQ(reg::uart::FBRD_115200, kickos::rp2xxx::pl011_fbrd(XOSC_HZ, BAUD));
    }

    TEST(ClockBringupRp2xxx, a_second_entry_never_resets_the_pll_the_core_runs_from)
    {
        ASSERT_NO_FATAL_FAILURE(enter_again());
        EXPECT_EQ(ct::bring_up(), reg::clocks::CLK_SYS_HZ);
        EXPECT_FALSE(g_core_stopped) << "PLL_SYS was reset with clk_sys on it";
        EXPECT_TRUE(ct::console_clk_on_pll());
    }

    TEST(ClockBringupRp2xxx, a_second_entry_whose_pll_never_locks_reports_the_crystal)
    {
        ASSERT_NO_FATAL_FAILURE(enter_again());
        rf::seed(reg::clocks::CLK_REF_CTRL + 0x4u, 3u << 16); // CLK_REF_DIV
        rf::plant_timeout(reg::pll::CS, reg::pll::CS_LOCK);
        EXPECT_EQ(ct::bring_up(), kickos::rp2xxx::part::clk_ref_xosc_hz());
        EXPECT_FALSE(g_core_stopped) << "PLL_SYS was reset with clk_sys on it";
        EXPECT_FALSE(ct::console_clk_on_pll());
        EXPECT_EQ(ct::clk_peri_hz(), XOSC_HZ);
    }

    TEST(ClockBringupRp2xxx, a_crystal_that_never_starts_stays_on_the_rosc)
    {
        struct Case
        {
            uintptr_t reg;
            uint32_t mask;
            char const* what;
        };
        Case const cases[] = {
            {reg::xosc::STATUS, reg::xosc::STATUS_STABLE, "the crystal is never stable"},
            {reg::clocks::CLK_REF_SELECTED, reg::clocks::CLK_REF_SELECTED_XOSC,
             "clk_ref never confirms the crystal"},
        };
        for (Case const& c : cases)
        {
            power_on();
            rf::plant_timeout(c.reg, c.mask);
            EXPECT_EQ(ct::bring_up(), reg::clocks::ROSC_NOMINAL_HZ) << c.what;
            EXPECT_FALSE(rf::touched(reg::pll::CS)) << c.what << ": PLL_SYS was started";
            EXPECT_FALSE(rf::touched(reg::clocks::CLK_SYS_CTRL)) << c.what;
            EXPECT_EQ(rf::value(reg::clocks::CLK_PERI_CTRL), reg::clocks::CLK_PERI_ENABLE_CLK_SYS)
                << c.what;
            EXPECT_EQ(ct::clk_peri_hz(), 0u) << c.what << ": the ring oscillator's rate is not known";
        }
    }

    TEST(ClockBringupRp2xxx, clk_peri_has_no_rate_while_stopped_killed_or_on_another_source)
    {
        power_on();
        EXPECT_EQ(ct::clk_peri_hz(), 0u) << "ENABLE resets clear";
        (void)ct::bring_up();
        ASSERT_EQ(ct::clk_peri_hz(), reg::clocks::CLK_SYS_HZ);
        constexpr uint32_t ENABLE = 1u << 11;
        constexpr uint32_t KILL = 1u << 10;
        constexpr uint32_t AUXSRC_PLL_USB = 0x2u << 5;
        constexpr uint32_t AUXSRC_ROSC = 0x3u << 5;
        rf::seed(reg::clocks::CLK_PERI_CTRL, reg::clocks::CLK_PERI_ENABLE_CLK_SYS | KILL);
        EXPECT_EQ(ct::clk_peri_hz(), 0u) << "killed";
        rf::seed(reg::clocks::CLK_PERI_CTRL, reg::clocks::CLK_PERI_ENABLE_CLK_SYS & ~ENABLE);
        EXPECT_EQ(ct::clk_peri_hz(), 0u) << "stopped";
        rf::seed(reg::clocks::CLK_PERI_CTRL, ENABLE | AUXSRC_ROSC);
        EXPECT_EQ(ct::clk_peri_hz(), 0u) << "the ring oscillator";
        rf::seed(reg::clocks::CLK_PERI_CTRL, ENABLE | AUXSRC_PLL_USB);
        EXPECT_EQ(ct::clk_peri_hz(), 0u) << "PLL_USB, which this boot does not bring up for it";
        // The RP2350's read-only ENABLED bit must not matter (Table 562).
        rf::seed(reg::clocks::CLK_PERI_CTRL, reg::clocks::CLK_PERI_ENABLE_XOSC | (1u << 28));
        EXPECT_EQ(ct::clk_peri_hz(), XOSC_HZ);
    }
}
