// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// STM32F411 USART register map (RM0383 sec.19.6), classic SR/DR layout, as offsets from an
// instance's base.
//
// Every access must be a half-word or word (RM0383 sec.19.6): the byte lanes are not
// individually addressable.

#ifndef KICKOS_ARCH_ARM_CHIP_STM32F411_REGS_USART_H
#define KICKOS_ARCH_ARM_CHIP_STM32F411_REGS_USART_H

#include <stdint.h>

namespace kickos::stm32f411::reg::usart
{
    // Instance-relative offsets (RM0383 sec.19.6.8 Table 88).
    constexpr uintptr_t SR_OFFSET = 0x00u;
    constexpr uintptr_t DR_OFFSET = 0x04u;
    constexpr uintptr_t BRR_OFFSET = 0x08u;
    constexpr uintptr_t CR1_OFFSET = 0x0Cu;
    constexpr uintptr_t CR2_OFFSET = 0x10u;
    constexpr uintptr_t CR3_OFFSET = 0x14u;
    constexpr uintptr_t GTPR_OFFSET = 0x18u;

    // SR (RM0383 sec.19.6.1).
    constexpr uint32_t SR_PE = 1u << 0;
    constexpr uint32_t SR_FE = 1u << 1;
    constexpr uint32_t SR_NF = 1u << 2;   // noise detected on a frame that still framed
    constexpr uint32_t SR_ORE = 1u << 3;
    constexpr uint32_t SR_IDLE = 1u << 4;
    constexpr uint32_t SR_RXNE = 1u << 5;
    constexpr uint32_t SR_TC = 1u << 6;
    constexpr uint32_t SR_TXE = 1u << 7;
    constexpr uint32_t SR_LBD = 1u << 8;
    constexpr uint32_t SR_CTS = 1u << 9;

    // Every one of these is cleared by a read of SR followed by an access to DR
    // (RM0383 sec.19.6.1). ORE in particular is NOT cleared by a bare DR read, and with
    // RXNEIE armed it holds the single USART vector asserted forever.
    constexpr uint32_t SR_RX_ERRORS = SR_PE | SR_FE | SR_NF | SR_ORE;

    // CR1 (RM0383 sec.19.6.4).
    constexpr uint32_t CR1_SBK = 1u << 0;
    constexpr uint32_t CR1_RWU = 1u << 1;
    constexpr uint32_t CR1_RE = 1u << 2;
    constexpr uint32_t CR1_TE = 1u << 3;
    constexpr uint32_t CR1_IDLEIE = 1u << 4;
    // Arms ORE as well as RXNE (RM0383 sec.19.4 Table 86); FE and NF reach the vector only
    // through CR3.EIE with CR3.DMAR set, which is why an 8N1 driver sees neither.
    constexpr uint32_t CR1_RXNEIE = 1u << 5;
    constexpr uint32_t CR1_TCIE = 1u << 6;
    constexpr uint32_t CR1_TXEIE = 1u << 7;
    constexpr uint32_t CR1_PEIE = 1u << 8;
    constexpr uint32_t CR1_PS = 1u << 9;      // 0 = even, 1 = odd
    constexpr uint32_t CR1_PCE = 1u << 10;
    constexpr uint32_t CR1_WAKE = 1u << 11;
    // M = 0 is an 8-bit frame TOTAL: parity REPLACES the eighth data bit
    // (RM0383 sec.19.3.7 Table 85). 8 data bits plus parity is M = 1.
    constexpr uint32_t CR1_M = 1u << 12;
    constexpr uint32_t CR1_UE = 1u << 13;
    constexpr uint32_t CR1_OVER8 = 1u << 15; // 0 = 16 samples per bit, 1 = 8

    // CR2 (RM0383 sec.19.6.5). STOP is bits 13:12 and 2 stop bits is 0b10, NOT 0b01: 01 is
    // the half stop bit of Smartcard mode, which frames every byte wrong at the right baud.
    constexpr uint32_t CR2_STOP_SHIFT = 12;
    constexpr uint32_t CR2_STOP_MASK = 0x3u << CR2_STOP_SHIFT;
    constexpr uint32_t CR2_STOP_1 = 0u << CR2_STOP_SHIFT;
    constexpr uint32_t CR2_STOP_2 = 2u << CR2_STOP_SHIFT;
    constexpr uint32_t CR2_LBCL = 1u << 8;
    constexpr uint32_t CR2_CPHA = 1u << 9;
    constexpr uint32_t CR2_CPOL = 1u << 10;
    constexpr uint32_t CR2_CLKEN = 1u << 11;
    constexpr uint32_t CR2_LINEN = 1u << 14;

    // CR3 (RM0383 sec.19.6.6).
    constexpr uint32_t CR3_EIE = 1u << 0;
    constexpr uint32_t CR3_IREN = 1u << 1;
    constexpr uint32_t CR3_IRLP = 1u << 2;
    constexpr uint32_t CR3_HDSEL = 1u << 3;
    constexpr uint32_t CR3_NACK = 1u << 4;
    constexpr uint32_t CR3_SCEN = 1u << 5;
    constexpr uint32_t CR3_DMAR = 1u << 6;
    constexpr uint32_t CR3_DMAT = 1u << 7;
    constexpr uint32_t CR3_RTSE = 1u << 8;
    constexpr uint32_t CR3_CTSE = 1u << 9;
    constexpr uint32_t CR3_CTSIE = 1u << 10;
    constexpr uint32_t CR3_ONEBIT = 1u << 11;

    // baud = fCK / (8 x (2 - OVER8) x USARTDIV) (RM0383 Rev 4 sec.19.3.4 Equation 1), with
    // BRR[15:4] the mantissa of USARTDIV and BRR[3:0] its fraction (sec.19.6.3).
    //
    // OVER8=0: the fraction is 4 bits, so BRR as a whole is the clocks per bit.
    constexpr uint32_t BRR_MASK = 0xFFFFu;
    // USARTDIV below 1 turns the generator off, so BRR under 16 is not a rate.
    constexpr uint32_t BRR_MIN = 16u;

    // OVER8=1: the fraction is 3 bits and BRR[3] is not considered and must be kept clear, so the
    // clocks per bit are the mantissa and BRR[2:0]. USARTDIV 1 is 8 of them, fPCLK / 8.
    constexpr uint32_t OVER8_CLOCKS_MIN = 8u;

    constexpr uint32_t brr_over8(uint32_t clocks)
    {
        return ((clocks >> 3) << 4) | (clocks & 0x7u);
    }

    constexpr uint32_t over8_clocks(uint32_t brr)
    {
        return (((brr & BRR_MASK) >> 4) << 3) | (brr & 0x7u);
    }

    constexpr uint32_t BAUD_115200 = 115200u;
}

#endif
