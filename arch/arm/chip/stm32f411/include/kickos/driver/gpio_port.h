// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// An STM32F411 port, through the bit-band alias of its GPIOx_IDR and GPIOx_ODR, one word a pin (RM0383
// Rev 4, 2.3.3, 8.4.5 and 8.4.6): the region that would hold GPIOx_BSRR
// holds GPIOx_MODER too. The pins of one call move one after another. Each write is one read and write
// of the port on the bus, which nothing the core runs can split.
// The word kos_pinmux_set takes carries the direction, so nothing here sets it.
//
// `regs` is the port's window, `bank` which 32 of its pins a call is about, and `mask` their bits.

#ifndef KICKOS_DRIVER_GPIO_PORT_H
#define KICKOS_DRIVER_GPIO_PORT_H

#include <kickos/driver/gpio_reg.h>

#include <stdint.h>

#define KOS_GPIO_PORT_SET_IS_ATOMIC 1
#define KOS_GPIO_PORT_TOGGLE_IS_ATOMIC 0

#ifdef __cplusplus
extern "C"
{
#endif

    enum
    {
        KOS_GPIO_PORT_IN = 0x00,
        KOS_GPIO_PORT_OUT = 0x80
    };

    static inline void kos_gpio_port_set(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        while (mask != 0u)
        {
            uintptr_t const pin = (uintptr_t)__builtin_ctz(mask);
            kos_gpio_reg_write(regs + KOS_GPIO_PORT_OUT + 4u * pin, 1u);
            mask &= mask - 1u;
        }
    }

    static inline void kos_gpio_port_clear(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        while (mask != 0u)
        {
            uintptr_t const pin = (uintptr_t)__builtin_ctz(mask);
            kos_gpio_reg_write(regs + KOS_GPIO_PORT_OUT + 4u * pin, 0u);
            mask &= mask - 1u;
        }
    }

    static inline void kos_gpio_port_toggle(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        while (mask != 0u)
        {
            uintptr_t const pin = (uintptr_t)__builtin_ctz(mask);
            kos_gpio_reg_write(regs + KOS_GPIO_PORT_OUT + 4u * pin, kos_gpio_reg_read(regs + KOS_GPIO_PORT_OUT + 4u * pin) ^ 1u);
            mask &= mask - 1u;
        }
    }

    static inline void kos_gpio_port_write(uintptr_t regs, uint32_t bank, uint32_t mask, uint32_t value)
    {
        (void)bank;
        while (mask != 0u)
        {
            uintptr_t const pin = (uintptr_t)__builtin_ctz(mask);
            kos_gpio_reg_write(regs + KOS_GPIO_PORT_OUT + 4u * pin, (value >> pin) & 1u);
            mask &= mask - 1u;
        }
    }

    static inline uint32_t kos_gpio_port_read(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        uint32_t levels = 0u;
        while (mask != 0u)
        {
            uintptr_t const pin = (uintptr_t)__builtin_ctz(mask);
            levels |= (kos_gpio_reg_read(regs + KOS_GPIO_PORT_IN + 4u * pin) & 1u) << pin;
            mask &= mask - 1u;
        }
        return levels;
    }

#ifdef __cplusplus
}
#endif

#endif
