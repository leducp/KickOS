// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the CV1800B's ETH0 adds to the block (system/driver/dw_mac/dw_mac_regs.h). The CV1800B/CV1801B preliminary
// datasheet, 5.1, names some of its registers. The figures below are measured on the part.

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_REGS_DW_MAC_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_REGS_DW_MAC_H

#include <stdint.h>

namespace kickos::dw_mac
{
    // The datasheet names no slowest clock, and the gate gives one alone (eth_gate.h).
    constexpr uint32_t CLOCK_MIN_HZ = 1u;
    // A step of the receive interrupt watchdog, in clocks of clk_axi4_eth0 (measured).
    constexpr uint32_t WATCHDOG_CLOCKS = 256u;
    // HW_FEATURE reads 0x420D5925, whose ENHDESSEL, bit 24, is 0.
    constexpr bool ENHANCED_DESCRIPTORS = false;
    // BUS_MODE as the port runs: bursts of 32 at most. Fixed ones need a register of the AXI master that no manual at
    // hand describes.
    constexpr uint32_t BUS_MODE_RUN = 32u << 8;
    // The PHY inside the chip gives no clock until this register of it powers its analog part. Register 31 selects the
    // page (vendor SDK, u-boot drivers/net/phy/cvitek.c, no document).
    constexpr uint16_t PHY_POWER_PAGE = 0x0500u;
    constexpr uint32_t PHY_POWER = 16u;
    constexpr uint16_t PHY_POWER_ON = 0x0C7Fu;
}

#endif
