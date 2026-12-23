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
    using Reg = volatile uint32_t& (*)(uintptr_t address);

    // func encoding:
    //   [1:0] the MODER field, verbatim (00 input, 01 output, 10 alternate function, 11 analog)
    //   [7:4] the AF number, 0 but in the alternate function mode
    //   [8]   preset an output high
    // PUPDR and OSPEEDR stay at reset.
    constexpr uint32_t MODE = 0x3u;
    constexpr uint32_t AF_SHIFT = 4u;
    constexpr uint32_t AF_MASK = 0xFu;
    constexpr uint32_t OUT_HIGH = 1u << 8;

    constexpr int refusal(uint32_t func)
    {
        uint32_t const mode = func & MODE;
        if ((func & ~(MODE | (AF_MASK << AF_SHIFT) | OUT_HIGH)) != 0u
            or ((func & OUT_HIGH) != 0u and mode != reg::gpio::MODER_OUTPUT)
            or (((func >> AF_SHIFT) & AF_MASK) != 0u and mode != reg::gpio::MODER_AF))
        {
            return -KOS_EINVAL;
        }
        return 0;
    }

    // `base` is the pin's port.
    inline void write(uintptr_t base, uint32_t pin, uint32_t func, Reg r)
    {
        uint32_t const mode = func & MODE;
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
        uint32_t const moder = r(base + reg::gpio::MODER) & ~(MODE << (pin * 2u));
        r(base + reg::gpio::MODER) = moder | (mode << (pin * 2u));
    }
}

#endif
