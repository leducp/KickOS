// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RX72M I/O-port register offsets + fields. From the RX72M Group User's Manual: Hardware
// (r01uh0804ej0120, Rev.1.20) sec.22.

#ifndef KICKOS_ARCH_RX_CHIP_RX72M_REGS_PORT_H
#define KICKOS_ARCH_RX_CHIP_RX72M_REGS_PORT_H

#include <stdint.h>

#include <kickos/chip_mmap.h>

namespace kickos::rx::reg::port
{
    // Register blocks (one byte per port): PORTn.<reg> = block + n (UM sec.22.3).
    constexpr uintptr_t PDR_BASE = mmap::PORT + 0x00;  // direction
    constexpr uintptr_t PODR_BASE = mmap::PORT + 0x20; // output data
    constexpr uintptr_t PIDR_BASE = mmap::PORT + 0x40; // pin state (readable whatever PDR/PMR hold)
    constexpr uintptr_t PMR_BASE = mmap::PORT + 0x60;  // mode (peripheral vs GPIO)

    // Port index runs 0..9, A..H, J..N, Q as a DENSE 0..0x17 (PORTG is 0x10, PORTQ is
    // 0x17): the letters skip I, O and P, the addresses do not (UM sec.22.3 lists).

    constexpr uintptr_t pmr(uint32_t p) { return PMR_BASE + p; }

    // ODR0 holds two bits a pin for pins 0 to 3 and ODR1 for 4 to 7, a pair per port; PCR and DSCR
    // are a byte per port and a bit per pin (UM sec.22.3.5 to 22.3.8).
    constexpr uintptr_t odr(uint32_t p, uint32_t pin) { return mmap::PORT + 0x80 + p * 2u + pin / 4u; }
    constexpr uintptr_t pcr(uint32_t p) { return mmap::PORT + 0xC0 + p; }
    constexpr uintptr_t dscr(uint32_t p) { return mmap::PORT + 0xE0 + p; }

    // The row-bit numbering the chip file's `gpio` functions use.
    constexpr uint32_t port_of(uint32_t row_bit) { return row_bit / 8u; }
    constexpr uint8_t mask_of(uint32_t row_bit) { return static_cast<uint8_t>(1u << (row_bit % 8u)); }
    constexpr uint32_t pin_of(uint32_t row_bit) { return row_bit % 8u; }
}

#endif
