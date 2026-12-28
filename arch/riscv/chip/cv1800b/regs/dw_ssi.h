// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The DW_apb_ssi as the CV1800B seats it, a master only. Offsets and bits: CV1800B/CV1801B preliminary
// datasheet, 12.3.6 (overview) and 12.3.7 (registers). The registers start at the window's base.

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_REGS_DW_SSI_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_REGS_DW_SSI_H

#include <stdint.h>

namespace kickos::dw_ssi
{
    // Each of the two, as TXFTLR and RXFTLR state it. The part took 12 frames when tried.
    constexpr uint32_t FIFO_DEPTH = 8u;
    constexpr uint32_t RATE_MAX_HZ = 46875000u; // 12.3.2

    constexpr uintptr_t REG_CTRLR0 = 0x00;
    constexpr uintptr_t REG_SSIENR = 0x08;
    constexpr uintptr_t REG_SER = 0x10;
    constexpr uintptr_t REG_BAUDR = 0x14;
    constexpr uintptr_t REG_RXFTLR = 0x1C;
    constexpr uintptr_t REG_RXFLR = 0x24;
    constexpr uintptr_t REG_SR = 0x28;
    constexpr uintptr_t REG_IMR = 0x2C; // 1: the source interrupts
    constexpr uintptr_t REG_DR = 0x60;
    constexpr uint32_t SPAN = 0xF4u; // RX_SAMPLE_DLY is the last register

    // Bits 3:0 are the bits per frame, less one. FRF 0 is the Motorola format, and TMOD 0 both ways at once.
    constexpr uint32_t CTRLR0_SCPOL = 1u << 7;
    constexpr uint32_t CTRLR0_SCPH = 1u << 6;

    constexpr uint32_t SSIENR_SSI_EN = 1u << 0;
    constexpr uint32_t SER_SLAVE0 = 1u << 0;

    constexpr uint32_t SR_BUSY = 1u << 0;

    constexpr uint32_t INT_RXF = 1u << 4;
}

#endif
