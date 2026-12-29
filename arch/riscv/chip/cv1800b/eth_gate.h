// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The clock and the reset of ETH0, in the kernel's CLKGEN and RSTGEN: what the peripheral seams of arch.h do for its
// holder. CV1800B/CV1801B preliminary datasheet, 3.1.3.2 (SOFT_RSTN_0) and 3.2.9 (clk_en_0). Its other clock,
// clk_500m_eth0, is not used over RMII (measured).
//
// THE PHY inside the chip gives ETH0 the clock of its frames, and without it the block never leaves its own reset. The
// boot loader starts that PHY. After a reset of it (SOFT_RSTN_3 bits 0 and 1) that clock does not come back, and the
// datasheet does not say what would bring it (measured): nothing here touches those bits.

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

    // clk_axi4_eth0, which its registers, its DMA and MDC run on: clk_axi4 as the loader leaves it (measured by MDC).
    constexpr uint32_t CLOCK_HZ = 300000000u;

    // `at` is where the kernel reaches physical address 0. False for a block that stays in reset.
    inline bool enable(uintptr_t at)
    {
        r32(at + CLK_EN_0) = r32(at + CLK_EN_0) | EN_0_ETH0;
        r32(at + SOFT_RSTN_0) = r32(at + SOFT_RSTN_0) | RSTN_0_ETH0;
        return (r32(at + SOFT_RSTN_0) & RSTN_0_ETH0) != 0u;
    }
}

#endif
