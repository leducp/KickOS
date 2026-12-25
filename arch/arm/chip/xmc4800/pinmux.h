// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What KOS_SYS_PINMUX_SET writes of a pin, over the register accessor the chip passes, so a host
// unit test can pin it.

#ifndef KICKOS_ARCH_ARM_CHIP_XMC4800_PINMUX_H
#define KICKOS_ARCH_ARM_CHIP_XMC4800_PINMUX_H

#include <kickos/sys/errno.h>

#include <stdint.h>

#include "regs/port.h"

namespace kickos::xmc::pinmux
{
    // The accessor is a template argument, so every register access is a direct call at most: this
    // runs under a system call, whose stack the build bounds.
    using Reg = volatile uint32_t& (*)(uintptr_t address);

    // func encoding (XMC4700/XMC4800 Reference Manual V1.3):
    //   [4:0] the PC code of Pn_IOCR (Table 26-5), pull and open drain included
    //   [7:5] PDx of Pn_PDR (Table 26-6), with bit 8 alone
    //   [8]   the word carries PDx; without it the pin takes the reset code, 2
    constexpr uint32_t PD_SHIFT = 5u;
    constexpr uint32_t PD_MASK = 0x7u;
    constexpr uint32_t PD_ARM = 1u << 8;
    constexpr uint32_t PD_RESET = 2u;
    constexpr uint32_t FIELDS = reg::port::PC_FIELD_MASK | (PD_MASK << PD_SHIFT) | PD_ARM;
    // P14 and P15 are analog pins with a digital input: no PDR, and no output.
    constexpr uint32_t FIRST_ANALOG_PORT = 14u;

    constexpr int refusal(uint32_t port, uint32_t func)
    {
        bool const states_pd = (func & PD_ARM) != 0u;
        if ((func & ~FIELDS) != 0u or (not states_pd and ((func >> PD_SHIFT) & PD_MASK) != 0u)
            or (states_pd and port >= FIRST_ANALOG_PORT))
        {
            return -KOS_EINVAL;
        }
        return 0;
    }

    template <Reg r>
    void write(uint32_t port, uint32_t pin, uint32_t func)
    {
        // The pad driver first: the pin must not start driving at a strength of the last holder's.
        if (port < FIRST_ANALOG_PORT)
        {
            uint32_t mode = PD_RESET;
            if ((func & PD_ARM) != 0u)
            {
                mode = (func >> PD_SHIFT) & PD_MASK;
            }
            uintptr_t const pdr = reg::port::base(port) + reg::port::pdr_off(pin);
            uint32_t const pd_shift = reg::port::pd_shift(pin);
            r(pdr) = (r(pdr) & ~(PD_MASK << pd_shift)) | (mode << pd_shift);
        }
        uintptr_t const iocr = reg::port::base(port) + reg::port::iocr_off(pin);
        uint32_t const shift = reg::port::pc_shift(pin);
        r(iocr) = (r(iocr) & ~(reg::port::PC_FIELD_MASK << shift))
                  | ((func & reg::port::PC_FIELD_MASK) << shift);
    }
}

#endif
