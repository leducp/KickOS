// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The 16550 as the CV1800B seats it. Offsets, widths and bits: CV1800B/CV1801B preliminary
// datasheet, 12.2.4.1 (clock), 12.2.5 (overview) and 12.2.6 (registers); bit names as in the
// PC16550D data sheet, SNLS378C. The datasheet calls MCR's bits 0 and 4 reserved.
//
// Not in the datasheet, read or measured on the part:
// - It is a Synopsys DW_apb_uart 3.21: 0x44570110 at offset 0xFC, 0x3331322A at 0xF8.
// - LCR drops a write while USR.BUSY is set, which one unread character does, and the write raises
//   the busy interrupt, which IER does not gate and a read of USR clears.
// - MCR bit 4 is the loopback: the receiver off its pin, the transmit pin at mark.
// - A receive FIFO reset leaves a pending character timeout raised, and a read of RBR clears it.
// - The software reset stops the baud generator, and LCR then takes a write at once.

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_REGS_NS16550_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_REGS_NS16550_H

#include <stdint.h>

#define KICKOS_NS16550_LCR_NEEDS_IDLE 1

namespace kickos::ns16550
{
    // The 25 MHz crystal, the reset selection of the UART clocks, which the loader leaves.
    constexpr uint32_t CLOCK_HZ = 25000000u;

    constexpr uint32_t TX_FIFO_DEPTH = 32u; // 12.2.2

    constexpr uint32_t REG_BITS = 32u;

    // DLL and DLM take the places of RBR/THR and IER while LCR.DLAB is set.
    constexpr uintptr_t REG_RBR = 0x00;
    constexpr uintptr_t REG_THR = 0x00;
    constexpr uintptr_t REG_DLL = 0x00;
    constexpr uintptr_t REG_IER = 0x04;
    constexpr uintptr_t REG_DLM = 0x04;
    constexpr uintptr_t REG_FCR = 0x08;
    constexpr uintptr_t REG_LCR = 0x0C;
    constexpr uintptr_t REG_MCR = 0x10;
    constexpr uintptr_t REG_LSR = 0x14;
    constexpr uintptr_t REG_USR = 0x7C;
    constexpr uintptr_t REG_SRR = 0x88;

    constexpr uint32_t IER_ERBFI = 1u << 0;
    constexpr uint32_t IER_ETBEI = 1u << 1;
    constexpr uint32_t IER_ELSI = 1u << 2;

    constexpr uint32_t FCR_ENABLE = 1u << 0;
    constexpr uint32_t FCR_RX_RESET = 1u << 1;
    constexpr uint32_t FCR_TX_RESET = 1u << 2;

    constexpr uint32_t LCR_WLS_8 = 3u << 0;
    constexpr uint32_t LCR_STB = 1u << 2; // 2 stop bits, 1.5 at a 5-bit word
    constexpr uint32_t LCR_PEN = 1u << 3;
    constexpr uint32_t LCR_EPS = 1u << 4;
    constexpr uint32_t LCR_STICK = 1u << 5; // with PEN: the parity bit is the inverse of EPS
    constexpr uint32_t LCR_DLAB = 1u << 7;

    constexpr uint32_t MCR_DTR = 1u << 0;
    constexpr uint32_t MCR_RTS = 1u << 1;
    constexpr uint32_t MCR_LOOP = 1u << 4;

    constexpr uint32_t LSR_DR = 1u << 0;
    constexpr uint32_t LSR_OE = 1u << 1;
    constexpr uint32_t LSR_PE = 1u << 2;
    constexpr uint32_t LSR_FE = 1u << 3;
    constexpr uint32_t LSR_BI = 1u << 4;
    constexpr uint32_t LSR_THRE = 1u << 5;
    constexpr uint32_t LSR_TEMT = 1u << 6;

    constexpr uint32_t USR_BUSY = 1u << 0;
    constexpr uint32_t USR_TFNF = 1u << 1; // the transmit FIFO takes a byte

    constexpr uint32_t SRR_ALL = 7u << 0; // the part and both FIFOs
}

#endif
