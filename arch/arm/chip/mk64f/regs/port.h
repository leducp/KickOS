// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// MK64FN1M0 PORT pin-control register map (K64 Sub-Family RM). PCRn = PORTx base +
// pin*4. Offsets/fields are instance-relative to a PORTx base (see mmap.h).

#ifndef KICKOS_ARCH_ARM_CHIP_MK64F_REGS_PORT_H
#define KICKOS_ARCH_ARM_CHIP_MK64F_REGS_PORT_H

#include <stdint.h>

namespace kickos::mk64f::reg::port
{
    constexpr uintptr_t PCR_STRIDE = 4u; // PCRn = base + pin*PCR_STRIDE

    // PCR MUX field [10:8]: ALT selection.
    constexpr uint32_t PCR_MUX_SHIFT = 8u;
    constexpr uint32_t PCR_MUX_MASK = 7u;
    constexpr uint32_t PCR_MUX_GPIO = 1u << 8; // MUX=001 = GPIO (ALT1)
    constexpr uint32_t PCR_LK = 1u << 15;      // locks PCR[15:0] until the next reset
    // The pin's interrupt (RM 11.5.1): what it is on, and its flag, which a 1 clears.
    constexpr uint32_t PCR_IRQC_SHIFT = 16u;
    constexpr uint32_t PCR_IRQC_MASK = 15u << PCR_IRQC_SHIFT;
    constexpr uint32_t PCR_IRQC_INTERRUPTS = 8u << PCR_IRQC_SHIFT; // set in every code that interrupts
    constexpr uint32_t PCR_ISF = 1u << 24;
    constexpr uintptr_t ISFR = 0xA0u; // ISF of the port's 32 pins (RM 11.5.4)
    // MUX and the pad bits PS, PE, SRE, PFE, ODE and DSE (RM 11.5.1).
    constexpr uint32_t PCR_FUNCTION_AND_PAD = 0x777u;
}

#endif
