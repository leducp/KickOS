// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// NXP i.MX RT1062 CCM clock-gating register map (RM ch.14). Only the CCGR gate
// roots KickOS touches; the full ARM-PLL/AHB clock tree (RM 14.7/14.8) is left
// as the boot ROM configured it (clock_init() is deferred). The ROM handoff
// state (RM Table 9-7 "ROM Clock Setting") is what fixes AHB_CLK_ROOT at 396 MHz
// and uart_clk_root at 20 MHz; see regs/lpuart.h for the UART-clock derivation.

#ifndef KICKOS_ARCH_ARM_CHIP_IMXRT1062_REGS_CCM_H
#define KICKOS_ARCH_ARM_CHIP_IMXRT1062_REGS_CCM_H

#include <kickos/chip_mmap.h>

#include <stdint.h>

namespace kickos::imxrt1062::reg::ccm
{
    constexpr uintptr_t CBCDR = mmap::CCM_BASE + 0x14u;
    constexpr uint32_t CBCDR_IPG_PODF_SHIFT = 8; // two bits, the divider less 1

    // Clock gating registers (RM 14.7). Each peripheral gate is a 2-bit CGn field.
    constexpr uintptr_t CCGR0 = mmap::CCM_BASE + 0x68u; // GPIO2: CG15 [31:30]
    constexpr uintptr_t CCGR1 = mmap::CCM_BASE + 0x6Cu; // GPT1: CG10 [21:20], CG11 [23:22]
    constexpr uintptr_t CCGR2 = mmap::CCM_BASE + 0x70u;
    constexpr uintptr_t CCGR3 = mmap::CCM_BASE + 0x74u;
    constexpr uintptr_t CCGR5 = mmap::CCM_BASE + 0x7Cu;
    constexpr uintptr_t CCGR6 = mmap::CCM_BASE + 0x80u;

    // The CGn field of a CCGR register, both bits set: on in every mode.
    constexpr uint32_t cg(uint32_t n)
    {
        return 3u << (2u * n);
    }
    constexpr uint32_t CCGR1_GPT1 = (3u << 20) | (3u << 22); // bus + serial, on
    constexpr uint32_t CCGR1_ENET = cg(5);
    constexpr uint32_t CCGR2_OCOTP = cg(6);
    // gpio2_clocks (RM 14.7.21). CCGR0 resets to all-ones and RM Table 9-6 does not list this
    // gate among the ones the boot ROM disables.
    constexpr uint32_t CCGR0_GPIO2 = 3u << 30;
}

#endif
