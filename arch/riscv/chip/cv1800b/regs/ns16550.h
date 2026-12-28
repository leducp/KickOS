// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The 16550 as the CV1800B seats it, one 32-bit register every 4 bytes (datasheet, 12.2.5). Only
// what the console uses.

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_REGS_NS16550_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_REGS_NS16550_H

#include <stdint.h>

namespace kickos::ns16550
{
    // DLL and DLM take the places of THR and IER while LCR.DLAB is set.
    constexpr uintptr_t REG_THR = 0x00;
    constexpr uintptr_t REG_DLL = 0x00;
    constexpr uintptr_t REG_IER = 0x04;
    constexpr uintptr_t REG_DLM = 0x04;
    constexpr uintptr_t REG_FCR = 0x08;
    constexpr uintptr_t REG_LCR = 0x0C;
    constexpr uintptr_t REG_MCR = 0x10;
    constexpr uintptr_t REG_LSR = 0x14;

    constexpr uint32_t FCR_ENABLE = 1u << 0;

    constexpr uint32_t LCR_WLS_8 = 3u << 0;
    constexpr uint32_t LCR_DLAB = 1u << 7;

    constexpr uint32_t MCR_DTR = 1u << 0;
    constexpr uint32_t MCR_RTS = 1u << 1;

    constexpr uint32_t LSR_THRE = 1u << 5;
    constexpr uint32_t LSR_TEMT = 1u << 6;
}

#endif
