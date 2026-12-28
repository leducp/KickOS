// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Arm PL022 (r1p4) register offsets and bits: RP2040 datasheet RP-008371-DS-1, 4.4.4. The RP2350's
// are the same (RP-008373-DS-2, 12.3).

#ifndef KICKOS_SYSTEM_DRIVER_PL022SPI_PL022_REGS_H
#define KICKOS_SYSTEM_DRIVER_PL022SPI_PL022_REGS_H

#include <stdint.h>

namespace kickos::pl022
{
    // Table 496.
    constexpr uintptr_t CR0 = 0x00u;
    constexpr uintptr_t CR1 = 0x04u;
    constexpr uintptr_t DR = 0x08u;
    constexpr uintptr_t SR = 0x0Cu;
    constexpr uintptr_t CPSR = 0x10u;
    constexpr uintptr_t IMSC = 0x14u;
    constexpr uintptr_t RIS = 0x18u;
    constexpr uintptr_t ICR = 0x20u;
    constexpr uintptr_t DMACR = 0x24u;
    constexpr uint32_t EXTENT = DMACR + 4u;

    // Table 497. FRF 0 is the Motorola format.
    constexpr uint32_t CR0_SCR_S = 8u;
    constexpr uint32_t CR0_SCR_MAX = 0xFFu;
    constexpr uint32_t CR0_SPH = 1u << 7;
    constexpr uint32_t CR0_SPO = 1u << 6;
    constexpr uint32_t CR0_DSS_MASK = 0xFu; // bits per frame, less one

    // Table 498. MS 0 is a master.
    constexpr uint32_t CR1_SSE = 1u << 1;

    // Table 500. BSY covers the transmit FIFO and the shifter.
    constexpr uint32_t SR_BSY = 1u << 4;
    constexpr uint32_t SR_RNE = 1u << 2;

    // Table 501, even values only.
    constexpr uint32_t CPSR_MIN = 2u;
    constexpr uint32_t CPSR_MAX = 254u;

    // Tables 502, 503 and 505: IMSC, RIS and ICR share their bits, and ICR has the low two.
    constexpr uint32_t INT_RX = 1u << 2;
    constexpr uint32_t INT_RT = 1u << 1;
    constexpr uint32_t INT_ROR = 1u << 0;

    // 4.4.2.4 and 4.4.2.5, and the level INT_RX is raised from (Table 502).
    constexpr uint32_t FIFO_DEPTH = 8u;
    constexpr uint32_t RX_LEVEL = FIFO_DEPTH / 2u;
}

#endif
