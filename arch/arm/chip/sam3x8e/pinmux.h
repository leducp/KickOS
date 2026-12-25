// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What KOS_SYS_PINMUX_SET writes of a clocked port's pin, over the register accessor the chip
// passes, so a host unit test can pin it.

#ifndef KICKOS_ARCH_ARM_CHIP_SAM3X8E_PINMUX_H
#define KICKOS_ARCH_ARM_CHIP_SAM3X8E_PINMUX_H

#include <kickos/sys/errno.h>

#include <stdint.h>

namespace kickos::sam3x8e::pinmux
{
    // The accessor is a template argument, so every register access is a direct call at most: this
    // runs under a system call, whose stack the build bounds.
    using Reg = volatile uint32_t& (*)(uintptr_t address);

    // PIO registers, one bit per pin (SAM3X/SAM3A datasheet Atmel-11057, 31.7). Write-only set and
    // clear pairs, but ABSR.
    constexpr uintptr_t PER = 0x00u;
    constexpr uintptr_t PDR = 0x04u;
    constexpr uintptr_t OER = 0x10u;
    constexpr uintptr_t ODR = 0x14u;
    constexpr uintptr_t SODR = 0x30u;
    constexpr uintptr_t CODR = 0x34u;
    constexpr uintptr_t MDER = 0x50u;
    constexpr uintptr_t MDDR = 0x54u;
    constexpr uintptr_t PUDR = 0x60u;
    constexpr uintptr_t PUER = 0x64u;
    constexpr uintptr_t ABSR = 0x70u;

    // func encoding:
    //   [4]  a peripheral, A or B by [0]; clear, the GPIO, an output or an input by [0]
    //   [5]  open drain
    //   [6]  pull-up off: every pull-up is on at reset (31.5.1), so 0 is on
    //   [7], [8]  a GPIO output starts low, or high; without either it keeps its latch
    constexpr uint32_t GPIO_OUT = 0x00u;
    constexpr uint32_t GPIO_IN = 0x01u;
    constexpr uint32_t PERIPH_A = 0x10u;
    constexpr uint32_t PERIPH_B = 0x11u;
    constexpr uint32_t FUNCTION = 0x11u;
    constexpr uint32_t OPEN_DRAIN = 1u << 5;
    constexpr uint32_t PULL_OFF = 1u << 6;
    constexpr uint32_t OUT_LOW = 1u << 7;
    constexpr uint32_t OUT_HIGH = 1u << 8;

    constexpr int refusal(uint32_t func)
    {
        uint32_t const level = func & (OUT_LOW | OUT_HIGH);
        if ((func & ~(FUNCTION | OPEN_DRAIN | PULL_OFF | OUT_LOW | OUT_HIGH)) != 0u
            or (level != 0u and (func & FUNCTION) != GPIO_OUT) or level == (OUT_LOW | OUT_HIGH))
        {
            return -KOS_EINVAL;
        }
        return 0;
    }

    // `base` is the pin's port. The pad comes before the function. A pin that becomes an input stops
    // driving before that, and a drain is set ahead of the level and dropped after it, so an
    // open-drain line is never driven high.
    template <Reg r>
    void write(uintptr_t base, uint32_t pin, uint32_t func)
    {
        uint32_t const mask = 1u << pin;
        uint32_t const function = func & FUNCTION;
        if (function == GPIO_IN)
        {
            r(base + ODR) = mask;
        }
        if ((func & OPEN_DRAIN) != 0u)
        {
            r(base + MDER) = mask;
        }
        if ((func & OUT_LOW) != 0u)
        {
            r(base + CODR) = mask;
        }
        if ((func & OUT_HIGH) != 0u)
        {
            r(base + SODR) = mask;
        }
        if ((func & OPEN_DRAIN) == 0u)
        {
            r(base + MDDR) = mask;
        }
        uintptr_t pull = PUER;
        if ((func & PULL_OFF) != 0u)
        {
            pull = PUDR;
        }
        r(base + pull) = mask;

        if (function == GPIO_OUT or function == GPIO_IN)
        {
            r(base + PER) = mask;
            if (function == GPIO_OUT)
            {
                r(base + OER) = mask;
            }
            return;
        }
        uint32_t absr = r(base + ABSR) & ~mask;
        if (function == PERIPH_B)
        {
            absr |= mask;
        }
        r(base + ABSR) = absr;
        r(base + PDR) = mask;
    }
}

#endif
