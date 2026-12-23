// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Arm PL011 register offsets and bits: Arm PrimeCell UART (PL011) TRM, DDI 0183G (r1p5), 3.3.

#ifndef KICKOS_ARCH_COMMON_PL011_REGS_H
#define KICKOS_ARCH_COMMON_PL011_REGS_H

#include <stdint.h>

namespace kickos::pl011
{
    // Table 3-1.
    constexpr uintptr_t DR = 0x00u;
    constexpr uintptr_t FR = 0x18u;
    constexpr uintptr_t IBRD = 0x24u;
    constexpr uintptr_t FBRD = 0x28u;
    constexpr uintptr_t LCR_H = 0x2Cu;
    constexpr uintptr_t CR = 0x30u;
    constexpr uintptr_t IFLS = 0x34u;
    constexpr uintptr_t IMSC = 0x38u;
    constexpr uintptr_t RIS = 0x3Cu;
    constexpr uintptr_t ICR = 0x44u;
    constexpr uintptr_t DMACR = 0x48u;

    // Table 3-2: FE, PE and BE belong to the character read; OE does not (2.4.3).
    constexpr uint32_t DR_FE = 1u << 8;
    constexpr uint32_t DR_PE = 1u << 9;
    constexpr uint32_t DR_BE = 1u << 10;
    constexpr uint32_t DR_OE = 1u << 11;

    // Table 3-4. BUSY covers the FIFO and the shifter, and stays set over a queued byte even
    // with the UART disabled.
    constexpr uint32_t FR_BUSY = 1u << 3;
    constexpr uint32_t FR_RXFE = 1u << 4;
    constexpr uint32_t FR_TXFF = 1u << 5;

    // Table 3-10.
    constexpr uint32_t LCR_H_PEN = 1u << 1;
    constexpr uint32_t LCR_H_EPS = 1u << 2;
    constexpr uint32_t LCR_H_STP2 = 1u << 3;
    constexpr uint32_t LCR_H_FEN = 1u << 4;
    constexpr uint32_t LCR_H_WLEN_S = 5u;
    constexpr uint32_t LCR_H_WLEN_8 = 3u << LCR_H_WLEN_S;
    constexpr uint32_t LCR_H_SPS = 1u << 7; // with PEN: the parity bit is the inverse of EPS

    // Table 3-12.
    constexpr uint32_t CR_UARTEN = 1u << 0;
    constexpr uint32_t CR_TXE = 1u << 8;
    constexpr uint32_t CR_RXE = 1u << 9;
    constexpr uint32_t CR_CTSEN = 1u << 15;
    constexpr uint32_t CR_RUN = CR_UARTEN | CR_TXE | CR_RXE;

    // Table 3-13, RXIFLSEL in [5:3] and TXIFLSEL in [2:0]. Both reset to 1/2.
    constexpr uint32_t IFLS_RX_1_8 = 0u << 3;
    constexpr uint32_t IFLS_TX_1_2 = 2u;
    constexpr uint32_t IFLS_RESET = (2u << 3) | 2u;

    // Tables 3-14 and 3-17: IMSC, RIS and ICR share their bits.
    constexpr uint32_t INT_RX = 1u << 4;
    constexpr uint32_t INT_TX = 1u << 5;
    constexpr uint32_t INT_RT = 1u << 6;
    constexpr uint32_t INT_FE = 1u << 7;
    constexpr uint32_t INT_PE = 1u << 8;
    constexpr uint32_t INT_BE = 1u << 9;
    constexpr uint32_t INT_OE = 1u << 10;
    constexpr uint32_t INT_ALL = 0x7FFu;

    constexpr uint32_t IBRD_MAX = 0xFFFFu;
    constexpr uint32_t FBRD_MASK = 0x3Fu;
}

#endif
