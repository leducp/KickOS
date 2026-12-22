// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The register access of the 16550 engine, which backs <kickos/driver/uart.h> on a
// memory-mapped 16550: the part's port-I/O form has no access here. A chip joins by giving its
// REGDIR a regs/ns16550.h that defines, in kickos::ns16550, the part's byte registers and bits,
// CLOCK_HZ and TX_FIFO_DEPTH.
//
// Register facts: Texas Instruments PC16550D data sheet, SNLS378C (June 1995, revised May 2015),
// sections 8.4.1 (FIFO interrupt mode), 8.5.1 (baud generator) and 8.6 (registers).
//
// kos_uart_flush POLLS LSR.TEMT, ASLEEP BETWEEN TWO READS: the part interrupts on its transmit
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
        return r8(regs + reg);
    }

    inline void wr(uintptr_t regs, uintptr_t reg, uint32_t value)
    {
        r8(regs + reg) = static_cast<uint8_t>(value);
    }
}

#endif
