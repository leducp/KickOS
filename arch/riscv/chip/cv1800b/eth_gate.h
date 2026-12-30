// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The clock and the resets of ETH0 and of the PHY inside the chip: what the peripheral seams of arch.h do for its
// holder. CV1800B/CV1801B preliminary datasheet, 3.1.3 (SOFT_RSTN_0, SOFT_RSTN_3) and 3.2.9 (clk_en_0). Its
// other clock, clk_500m_eth0, is not used over RMII (measured).
//
// THE PHY gives ETH0 the clock of its frames, and without it the block never leaves its own reset. Here the PHY leaves
// its resets, and its holder has it make that clock, over MDIO (regs/dw_mac.h). A PHY that runs is not disturbed.

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_ETH_GATE_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_ETH_GATE_H

#include <kickos/chip_mmap.h>
#include <kickos/io/mmio.h>

#include <stdint.h>

namespace kickos::cv1800b::eth_gate
{
    constexpr uintptr_t CLK_EN_0 = mmap::CLKGEN_BASE + 0x000;
    constexpr uint32_t EN_0_ETH0 = 1u << 26; // clk_axi4_eth0
    constexpr uintptr_t SOFT_RSTN_0 = mmap::RSTGEN_BASE + 0x000;
    constexpr uint32_t RSTN_0_ETH0 = 1u << 12; // 0: in reset

    constexpr uintptr_t SOFT_RSTN_3 = mmap::RSTGEN_BASE + 0x00C;
    constexpr uint32_t RSTN_3_PHY = 1u << 1 | 1u << 0; // its registers, and the PHY

    // Vendor SDK, u-boot drivers/net/phy/cvitek.c, no document.
    constexpr uintptr_t PHY_CONTROL = mmap::EPHY_BASE + 0x800;
    constexpr uint32_t PHY_SHUTDOWN = 1u << 0;
    constexpr uint32_t PHY_ANALOG_RSTN = 1u << 1;
    // The page also shows the PHY's MII registers: a read of one while this bit is 0 hangs the chip (measured).
    constexpr uint32_t PHY_DIGITAL_RSTN = 1u << 2;
    constexpr uint32_t PHY_LINKS = 1u << 3; // without it no link comes up, a loopback's included (measured)

    // clk_axi4_eth0, which its registers, its DMA and MDC run on: clk_axi4 as the loader leaves it (measured by MDC).
    constexpr uint32_t CLOCK_HZ = 300000000u;

    // `at` is where the kernel reaches physical address 0. False for a block that stays in reset. The PHY loses the MDIO
    // accesses of about the first 100 us out of its reset (measured), and nothing here waits for it.
    inline bool enable(uintptr_t at)
    {
        r32(at + CLK_EN_0) = r32(at + CLK_EN_0) | EN_0_ETH0;
        r32(at + SOFT_RSTN_3) = r32(at + SOFT_RSTN_3) | RSTN_3_PHY;
        r32(at + PHY_CONTROL)
            = (r32(at + PHY_CONTROL) & ~PHY_SHUTDOWN) | PHY_ANALOG_RSTN | PHY_DIGITAL_RSTN | PHY_LINKS;
        r32(at + SOFT_RSTN_0) = r32(at + SOFT_RSTN_0) | RSTN_0_ETH0;
        return (r32(at + SOFT_RSTN_0) & RSTN_0_ETH0) != 0u;
    }
}

#endif
