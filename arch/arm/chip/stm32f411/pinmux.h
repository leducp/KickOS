// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What KOS_SYS_PINMUX_SET writes of a clocked port's pin, over the register accessor the chip
// passes, so a host unit test can pin it.

#ifndef KICKOS_ARCH_ARM_CHIP_STM32F411_PINMUX_H
#define KICKOS_ARCH_ARM_CHIP_STM32F411_PINMUX_H

#include <kickos/sys/errno.h>

#include <stdint.h>

#include "regs/gpio.h"

namespace kickos::stm32f411::pinmux
{
    // The accessor is a template argument, so every register access is a direct call at most: this
    // runs under a system call, whose stack the build bounds.
    using Reg = volatile uint32_t& (*)(uintptr_t address);

    // func encoding:
    //   [1:0] the MODER field, verbatim (00 input, 01 output, 10 alternate function, 11 analog)
    //   [7:4] the AF number, 0 but in the alternate function mode
    //   [8]   preset an output high
    //   [9]   OTYPER: open drain
    //   [11:10] OSPEEDR, verbatim (0 low to 3 high)
    //   [13:12] PUPDR, verbatim (01 pull-up, 10 pull-down)
    // OTYPER, OSPEEDR and PUPDR are written 0 where the word leaves them 0. That is not what PA13 to
    // PA15, PB3 and PB4, the debug pins, reset to: they lose their pull, and PA13 and PB3 their
    // speed (RM0383 Rev 4, 8.4.3 and 8.4.4). The output level is kept without bit 8.
    constexpr uint32_t MODE = 0x3u;
    constexpr uint32_t AF_SHIFT = 4u;
    constexpr uint32_t AF_MASK = 0xFu;
    constexpr uint32_t OUT_HIGH = 1u << 8;
    constexpr uint32_t OPEN_DRAIN = 1u << 9;
    constexpr uint32_t SPEED_SHIFT = 10u;
    constexpr uint32_t PULL_SHIFT = 12u;
    constexpr uint32_t PULL_RESERVED = 0x3u;
    constexpr uint32_t FIELDS = MODE | (AF_MASK << AF_SHIFT) | OUT_HIGH | OPEN_DRAIN | (0x3u << SPEED_SHIFT)
                                | (0x3u << PULL_SHIFT);

    constexpr int refusal(uint32_t func)
    {
        uint32_t const mode = func & MODE;
        if ((func & ~FIELDS) != 0u or ((func >> PULL_SHIFT) & 0x3u) == PULL_RESERVED
            or ((func & OUT_HIGH) != 0u and mode != reg::gpio::MODER_OUTPUT)
            or (((func >> AF_SHIFT) & AF_MASK) != 0u and mode != reg::gpio::MODER_AF))
        {
            return -KOS_EINVAL;
        }
        return 0;
    }

    // The two-bit field of pin `pin` in `reg` set to `value`.
    template <Reg r>
    void field2(uintptr_t reg, uint32_t pin, uint32_t value)
    {
        uint32_t const kept = r(reg) & ~(0x3u << (pin * 2u));
        r(reg) = kept | (value << (pin * 2u));
    }

    // `base` is the pin's port.
    template <Reg r>
    void write(uintptr_t base, uint32_t pin, uint32_t func)
    {
        uint32_t const mode = func & MODE;
        // The drain ahead of the level and the function, so an open-drain line is never driven high.
        uint32_t otyper = r(base + reg::gpio::OTYPER) & ~(1u << pin);
        if ((func & OPEN_DRAIN) != 0u)
        {
            otyper |= 1u << pin;
        }
        r(base + reg::gpio::OTYPER) = otyper;
        // Level BEFORE MODER: a BSRR set on a still-input pin is inert and the MODER switch
        // then drives high directly. Reversed, the pin asserts the ODR reset level (low) first.
        if ((func & OUT_HIGH) != 0u)
        {
            r(base + reg::gpio::BSRR) = 1u << pin;
        }
        // AFR BEFORE MODER, so the pin never passes through the function an earlier holder left.
        if (mode == reg::gpio::MODER_AF)
        {
            uintptr_t const afr = base + reg::gpio::AFRL + (pin / 8u) * 4u;
            uint32_t const shift = (pin % 8u) * 4u;
            uint32_t const v = r(afr) & ~(AF_MASK << shift);
            r(afr) = v | (((func >> AF_SHIFT) & AF_MASK) << shift);
        }
        // The rest of the pad BEFORE MODER too.
        field2<r>(base + reg::gpio::OSPEEDR, pin, (func >> SPEED_SHIFT) & 0x3u);
        field2<r>(base + reg::gpio::PUPDR, pin, (func >> PULL_SHIFT) & 0x3u);
        field2<r>(base + reg::gpio::MODER, pin, mode);
    }
}

#endif
