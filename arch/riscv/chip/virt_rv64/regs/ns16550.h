// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The 16550 as this chip seats it. Register and bit names: Texas Instruments PC16550D data sheet,
// SNLS378C (June 1995, revised May 2015), section 8.6 (Tables 1 and 2, 8.6.2 to 8.6.7).

#ifndef KICKOS_ARCH_RISCV_CHIP_VIRT_RV64_REGS_NS16550_H
#define KICKOS_ARCH_RISCV_CHIP_VIRT_RV64_REGS_NS16550_H

#include <stdint.h>

namespace kickos::ns16550
{
    // Bytes between two registers, and bytes of one access to a register: 1 or 4.
    constexpr uintptr_t REG_SPACING = 1u;
    constexpr uint32_t REG_WIDTH = 1u;

    // The clock the divisor counts: `clock-frequency` of the `serial@10000000` node in the
    // device tree QEMU publishes.
    constexpr uint32_t CLOCK_HZ = 3686400u;

    constexpr uint32_t TX_FIFO_DEPTH = 16u; // 8.4.1

    // Register numbers (Table 2). DLL and DLM take the places of RBR/THR and IER while LCR.DLAB
    // is set.
    constexpr uintptr_t REG_RBR = 0;
    constexpr uintptr_t REG_THR = 0;
    constexpr uintptr_t REG_DLL = 0;
    constexpr uintptr_t REG_IER = 1;
    constexpr uintptr_t REG_DLM = 1;
    constexpr uintptr_t REG_FCR = 2;
    constexpr uintptr_t REG_LCR = 3;
    constexpr uintptr_t REG_MCR = 4;
    constexpr uintptr_t REG_LSR = 5;

    constexpr uint32_t IER_ERBFI = 1u << 0;
    constexpr uint32_t IER_ETBEI = 1u << 1;
    constexpr uint32_t IER_ELSI = 1u << 2;

    constexpr uint32_t FCR_ENABLE = 1u << 0;
    constexpr uint32_t FCR_RX_RESET = 1u << 1;
    constexpr uint32_t FCR_TX_RESET = 1u << 2;

    constexpr uint32_t LCR_WLS_MASK = 3u << 0; // the word length less 5
    constexpr uint32_t LCR_WLS_8 = 3u << 0;
    constexpr uint32_t LCR_STB = 1u << 2; // 2 stop bits, 1.5 at a 5-bit word
    constexpr uint32_t LCR_PEN = 1u << 3;
    constexpr uint32_t LCR_EPS = 1u << 4;
    constexpr uint32_t LCR_DLAB = 1u << 7;

    constexpr uint32_t MCR_DTR = 1u << 0;
    constexpr uint32_t MCR_RTS = 1u << 1;

    constexpr uint32_t LSR_DR = 1u << 0;
    constexpr uint32_t LSR_OE = 1u << 1;
    constexpr uint32_t LSR_PE = 1u << 2;
    constexpr uint32_t LSR_FE = 1u << 3;
    constexpr uint32_t LSR_BI = 1u << 4;
    constexpr uint32_t LSR_THRE = 1u << 5;
    constexpr uint32_t LSR_TEMT = 1u << 6;
}

#endif
