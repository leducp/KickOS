// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A SAM3X8E port from PIO_IFER at 0x20, which is where the window starts (Atmel-11057, 31.5.4 and 31.7).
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
        KOS_GPIO_PORT_SET = 0x10,
        KOS_GPIO_PORT_CLEAR = 0x14,
        KOS_GPIO_PORT_OUT = 0x18,
        KOS_GPIO_PORT_IN = 0x1C
    };

    static inline void kos_gpio_port_set(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_SET, mask);
    }

    static inline void kos_gpio_port_clear(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_CLEAR, mask);
    }

    static inline void kos_gpio_port_toggle(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        uint32_t const out = kos_gpio_reg_read(regs + KOS_GPIO_PORT_OUT);
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_SET, mask & ~out);
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_CLEAR, mask & out);
    }

    static inline void kos_gpio_port_write(uintptr_t regs, uint32_t bank, uint32_t mask, uint32_t value)
    {
        kos_gpio_port_set(regs, bank, mask & value);
        kos_gpio_port_clear(regs, bank, mask & ~value);
    }

    static inline uint32_t kos_gpio_port_read(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        (void)mask;
        return kos_gpio_reg_read(regs + KOS_GPIO_PORT_IN);
    }

#ifdef __cplusplus
}
#endif

#endif
