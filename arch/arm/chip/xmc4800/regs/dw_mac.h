// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the XMC4700's and XMC4800's ETH0 adds to the block (system/driver/dw_mac/dw_mac_regs.h). Reference Manual
// V1.3.

#ifndef KICKOS_ARCH_ARM_CHIP_XMC4800_REGS_DW_MAC_H
#define KICKOS_ARCH_ARM_CHIP_XMC4800_REGS_DW_MAC_H

#include <stdint.h>

namespace kickos::dw_mac
{
    // Of fSYS (15.5, p.15-107). MDC is divided from it too: measured, where 15.2.8.1 says fETH, which is half.
    constexpr uint32_t CLOCK_MIN_HZ = 100000000u;
    // A step of the receive interrupt watchdog, in clocks of fSYS: 256 of fETH, which is half of it (p.15-324;
    // measured).
    constexpr uint32_t WATCHDOG_CLOCKS = 512u;
    // HW_FEATURE.ENHDESSEL (p.15-331).
    constexpr bool ENHANCED_DESCRIPTORS = true;
    // BUS_MODE as the port runs: fixed bursts of 32 at most (p.15-300).
    constexpr uint32_t BUS_MODE_RUN = 1u << 16 | 32u << 8;
    // The PHY is a part of the board, and its standard registers power it: page 0 is none.
    constexpr uint16_t PHY_POWER_PAGE = 0u;
    constexpr uint32_t PHY_POWER = 0u;
    constexpr uint16_t PHY_POWER_ON = 0u;
}

#endif
