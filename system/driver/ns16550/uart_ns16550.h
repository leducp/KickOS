// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The register access of the 16550 engine, which backs <kickos/driver/uart.h> on a
// memory-mapped 16550: the part's port-I/O form has no access here. A chip joins by giving its
// REGDIR a regs/ns16550.h that defines, in kickos::ns16550, the part's registers and bits,
// CLOCK_HZ, TX_FIFO_DEPTH and REG_BITS, the width of a register access, 8 or 32, and the macro
// KICKOS_NS16550_LCR_NEEDS_IDLE: 1 for a part that drops a write to LCR while it is busy, which
// then defines REG_USR, USR_BUSY and MCR_LOOP too.
//
// Register facts: Texas Instruments PC16550D data sheet, SNLS378C, sections 8.4.1 (FIFO interrupt
// mode), 8.5.1 (baud generator) and 8.6 (registers).
//
// flush() POLLS LSR.TEMT, ASLEEP BETWEEN TWO READS: the part interrupts on its transmit
// FIFO going empty and on nothing when the shifter does (Table 5), and the class holds no line
// to wait on. Its bound is a time: TX_FIFO_DEPTH + 1 characters at the divisor in place.

#ifndef KICKOS_SYSTEM_DRIVER_NS16550_UART_NS16550_H
#define KICKOS_SYSTEM_DRIVER_NS16550_UART_NS16550_H

#include <kickos/io/mmio.h>

#include <regs/ns16550.h>

#include <stdint.h>

namespace kickos::ns16550
{
    inline uint32_t rd(uintptr_t regs, uintptr_t reg)
    {
        if constexpr (REG_BITS == 32)
        {
            return r32(regs + reg);
        }
        return r8(regs + reg);
    }

    inline void wr(uintptr_t regs, uintptr_t reg, uint32_t value)
    {
        if constexpr (REG_BITS == 32)
        {
            r32(regs + reg) = value;
            return;
        }
        r8(regs + reg) = static_cast<uint8_t>(value);
    }
}

#endif
