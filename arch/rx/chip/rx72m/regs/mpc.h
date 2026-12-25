// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RX72M MPC (multi-function pin controller) register offsets + fields for the SCI6
// console pins. From the RX72M Group User's Manual: Hardware (r01uh0804ej0120,
// Rev.1.20) sec.23; hand-rolled, clean-room. Bases: mmap.h.

#ifndef KICKOS_ARCH_RX_CHIP_RX72M_REGS_MPC_H
#define KICKOS_ARCH_RX_CHIP_RX72M_REGS_MPC_H

#include <stdint.h>

#include <kickos/chip_mmap.h>

namespace kickos::rx::reg::mpc
{
    constexpr uintptr_t PWPR = mmap::MPC + 0x1F;  // write-protect (sec.23.2.1)
    constexpr uint8_t PWPR_PFSWE = 1u << 6;       // PFS register write enable
    constexpr uint8_t PWPR_B0WI = 1u << 7;        // PFSWE write disable

    // Per-pin PFS block: PnmPFS = PFS + port*8 + bit (UM sec.23.2). PORTB = 0x0B.
    // The stride-8 formula holds across the whole file, PORT0 @0x0008C140 through
    // PORTQ @0x0008C1F8 (sec.23.2.2-23.2.24 address lists).
    constexpr uintptr_t PFS = mmap::MPC + 0x40;   // PFS block base (0x0008C140)

    constexpr uintptr_t pfs(uint32_t port, uint32_t pin) { return PFS + port * 8u + pin; }

    // PORTm.DSCR2, a byte per port and a bit per pin, among the MPC's registers (UM sec.22.3.9).
    constexpr uintptr_t dscr2(uint32_t port) { return mmap::MPC + 0x28 + port; }
}

#endif
