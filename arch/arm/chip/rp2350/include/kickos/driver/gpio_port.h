// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RP2350 GPIO in SIO (RP-008373-DS-2, 3.1.11). Bank 1 is GPIO32 to 47, each of its registers one word
// above bank 0's. The word kos_pinmux_set takes carries the direction, so nothing here sets it.
//
// `regs` is the port's window, `bank` which 32 of its pins a call is about, and `mask` their bits.

#ifndef KICKOS_DRIVER_GPIO_PORT_H
#define KICKOS_DRIVER_GPIO_PORT_H

#include <kickos/driver/gpio_reg.h>

#include <stdint.h>

#define KOS_GPIO_PORT_SET_IS_ATOMIC 1
#define KOS_GPIO_PORT_TOGGLE_IS_ATOMIC 1

#ifdef __cplusplus
extern "C"
{
#endif

    enum
    {
        KOS_GPIO_PORT_IN = 0x04,
        KOS_GPIO_PORT_SET = 0x18,
        KOS_GPIO_PORT_CLEAR = 0x20,
        KOS_GPIO_PORT_TOGGLE = 0x28
    };

    static inline void kos_gpio_port_set(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_SET + 4u * bank, mask);
    }

    static inline void kos_gpio_port_clear(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_CLEAR + 4u * bank, mask);
    }

    static inline void kos_gpio_port_toggle(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_TOGGLE + 4u * bank, mask);
    }

    static inline void kos_gpio_port_write(uintptr_t regs, uint32_t bank, uint32_t mask, uint32_t value)
    {
        kos_gpio_port_set(regs, bank, mask & value);
        kos_gpio_port_clear(regs, bank, mask & ~value);
    }

    static inline uint32_t kos_gpio_port_read(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)mask;
        return kos_gpio_reg_read(regs + KOS_GPIO_PORT_IN + 4u * bank);
    }

#ifdef __cplusplus
}
#endif

#endif
