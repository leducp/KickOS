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
    //   [9], [10]  a general purpose output starts low, or high; without either it keeps its latch
    //   [11]  alone: lets the pin go, an input with no pull, an analog pin's digital input off as at reset
    // The PC code HARDWARE is one the table reserves. It is an input that the peripheral of the pin's HWI0 and HWO0
    // columns (Table 26-12) turns into an output and back.
    constexpr uint32_t PD_SHIFT = 5u;
    constexpr uint32_t PD_MASK = 0x7u;
    constexpr uint32_t PD_ARM = 1u << 8;
    constexpr uint32_t PD_RESET = 2u;
    constexpr uint32_t OUT_LOW = 1u << 9;
    constexpr uint32_t OUT_HIGH = 1u << 10;
    constexpr uint32_t RELEASE = 1u << 11;
    constexpr uint32_t PC_OPEN_DRAIN = 0x8u; // of an output
    constexpr uint32_t HARDWARE = 0x15u;
    constexpr uint32_t PC_ALT4 = 0x14u;
    constexpr uint32_t FIELDS = reg::port::PC_FIELD_MASK | (PD_MASK << PD_SHIFT) | PD_ARM | OUT_LOW | OUT_HIGH;
    // P14 and P15 are analog pins with a digital input: no PDR, and no output.
    constexpr uint32_t FIRST_ANALOG_PORT = 14u;

    constexpr int refusal(uint32_t port, uint32_t func)
    {
        bool const states_pd = (func & PD_ARM) != 0u;
        uint32_t const level = func & (OUT_LOW | OUT_HIGH);
        if (func == RELEASE)
        {
            return 0;
        }
        uint32_t const code = func & reg::port::PC_FIELD_MASK;
        if ((code & ~PC_OPEN_DRAIN) > PC_ALT4 and code != HARDWARE)
        {
            return -KOS_EINVAL; // reserved
        }
        if ((func & ~FIELDS) != 0u or (not states_pd and ((func >> PD_SHIFT) & PD_MASK) != 0u)
            or ((states_pd or level != 0u) and port >= FIRST_ANALOG_PORT)
            or (level != 0u
                and (func & reg::port::PC_FIELD_MASK & ~PC_OPEN_DRAIN) != reg::port::PC_OUTPUT_PP_GP)
            or level == (OUT_LOW | OUT_HIGH))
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
        else
        {
            // The digital input of an analog pin is off at reset (26.8.3).
            uintptr_t const pdisc = reg::port::base(port) + reg::port::off::PDISC;
            uint32_t off = r(pdisc) & ~(1u << pin);
            if (func == RELEASE)
            {
                off |= 1u << pin;
            }
            r(pdisc) = off;
        }
        uint32_t code = func & reg::port::PC_FIELD_MASK;
        uint32_t hardware = 0u;
        if (code == HARDWARE)
        {
            code = reg::port::PC_INPUT_NOPULL;
            hardware = 0x1u; // HWI0 and HWO0
        }
        uintptr_t const iocr = reg::port::base(port) + reg::port::iocr_off(pin);
        uint32_t const shift = reg::port::pc_shift(pin);
        uint32_t const others = r(iocr) & ~(reg::port::PC_FIELD_MASK << shift);
        bool changes = false;
        if ((func & (OUT_LOW | OUT_HIGH)) != 0u)
        {
            bool const is_high = (r(reg::port::base(port) + reg::port::off::OUT) & (1u << pin)) != 0u;
            changes = is_high != ((func & OUT_HIGH) != 0u);
        }
        if (changes)
        {
            // One field holds the direction and the drain, so the pin passes through an input for the
            // level to change under neither the old one nor the new one.
            r(iocr) = others | (reg::port::PC_INPUT_NOPULL << shift);
            uint32_t omr = 1u << pin;
            if ((func & OUT_LOW) != 0u)
            {
                omr = 1u << (pin + reg::port::OMR_RESET_SHIFT);
            }
            r(reg::port::base(port) + reg::port::off::OMR) = omr;
        }
        r(iocr) = others | (code << shift);
        // Last, so a pin the debug port has at reset (P0.7, P0.8, P2.1) leaves it for a function that
        // is ready: while its field is set, the hardware can override IOCR (26.8.8).
        uintptr_t const hwsel = reg::port::base(port) + reg::port::off::HWSEL;
        r(hwsel) = (r(hwsel) & ~(0x3u << (pin * 2u))) | (hardware << (pin * 2u));
    }

}

#endif
