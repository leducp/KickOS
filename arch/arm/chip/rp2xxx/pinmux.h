// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a pin's func word (bringup_values.h) writes, over the register accessor the chip passes, so a
// host unit test can pin it.

#ifndef KICKOS_ARCH_ARM_CHIP_RP2XXX_PINMUX_H
#define KICKOS_ARCH_ARM_CHIP_RP2XXX_PINMUX_H

#include <stdint.h>

#include "bringup_values.h"

namespace kickos::rp2xxx
{
    // The accessor is a template argument, so every register access is a direct call at most: this
    // runs under a system call, whose stack the build bounds.
    using Reg = volatile uint32_t& (*)(uintptr_t address);

    // A pin's registers: its bit's SIO level and output enable, each set and cleared, its funcsel and
    // its pad.
    struct PinRegs
    {
        uintptr_t out_set;
        uintptr_t out_clr;
        uintptr_t oe_set;
        uintptr_t oe_clr;
        uintptr_t ctrl;
        uintptr_t pad;
    };

    // The part's pad bits: those every word clears, the output disable and the input enable.
    struct PadBits
    {
        uint32_t release;
        uint32_t od;
        uint32_t ie;
    };

    // The pad's settings and the SIO output come before the function, so it runs at no strength or
    // pull the last holder set and drives nothing it left there. The pad opens after the function.
    template <Reg r>
    void write_pin(PinRegs const& regs, PadBits const& bits, uint32_t pin, uint32_t func)
    {
        uint32_t pad = (r(regs.pad) & ~PAD_SETTINGS) | pad_settings(func);
        r(regs.pad) = pad;
        if ((func & PIN_SIO_LOW) != 0u)
        {
            r(regs.out_clr) = 1u << (pin % 32u);
        }
        if ((func & PIN_SIO_HIGH) != 0u)
        {
            r(regs.out_set) = 1u << (pin % 32u);
        }
        uintptr_t oe = regs.oe_clr;
        if ((func & PIN_SIO_OUT) != 0u)
        {
            oe = regs.oe_set;
        }
        r(oe) = 1u << (pin % 32u);
        r(regs.ctrl) = func & PIN_FUNCSEL_MASK;
        pad &= ~pad_clear(func, bits.release, bits.od);
        r(regs.pad) = pad;
        if ((func & PIN_INPUT) != 0u)
        {
            r(regs.pad) = pad | bits.ie;
        }
    }
}

#endif
