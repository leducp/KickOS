// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A CV1800B GPIO (CV1800B/CV1801B preliminary datasheet, 12.5.5). It has no register to set, clear or
// toggle a pin: each is a read and a write of the whole port. A pin that is an output reads back what the
// port drives, not what its pad shows.
//
// `regs` is the port's window, `bank` which 32 of its pins a call is about, and `mask` their bits.

#ifndef KICKOS_DRIVER_GPIO_PORT_H
#define KICKOS_DRIVER_GPIO_PORT_H

#include <kickos/driver/gpio_reg.h>

#include <stdint.h>

#define KOS_GPIO_PORT_SET_IS_ATOMIC 0
#define KOS_GPIO_PORT_TOGGLE_IS_ATOMIC 0

#ifdef __cplusplus
extern "C"
{
#endif

    enum
    {
        KOS_GPIO_PORT_OUT = 0x00,
        KOS_GPIO_PORT_DIRECTION = 0x04,
        KOS_GPIO_PORT_EXTERNAL = 0x50
    };

    static inline void kos_gpio_port_set(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        kos_gpio_reg_change(regs + KOS_GPIO_PORT_OUT, mask, mask);
    }

    static inline void kos_gpio_port_clear(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        kos_gpio_reg_change(regs + KOS_GPIO_PORT_OUT, mask, 0u);
    }

    static inline void kos_gpio_port_toggle(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_OUT, kos_gpio_reg_read(regs + KOS_GPIO_PORT_OUT) ^ mask);
    }

    static inline void kos_gpio_port_write(uintptr_t regs, uint32_t bank, uint32_t mask, uint32_t value)
    {
        (void)bank;
        kos_gpio_reg_change(regs + KOS_GPIO_PORT_OUT, mask, value);
    }

    static inline uint32_t kos_gpio_port_read(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        (void)mask;
        return kos_gpio_reg_read(regs + KOS_GPIO_PORT_EXTERNAL);
    }

    static inline void kos_gpio_port_output(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        kos_gpio_reg_change(regs + KOS_GPIO_PORT_DIRECTION, mask, mask);
    }

    static inline void kos_gpio_port_input(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        kos_gpio_reg_change(regs + KOS_GPIO_PORT_DIRECTION, mask, 0u);
    }

    // The outputs that drive a 1 now.
    static inline uint32_t kos_gpio_port_high(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        (void)mask;
        return kos_gpio_reg_read(regs + KOS_GPIO_PORT_OUT) & kos_gpio_reg_read(regs + KOS_GPIO_PORT_DIRECTION);
    }

#ifdef __cplusplus
}
#endif

#endif
