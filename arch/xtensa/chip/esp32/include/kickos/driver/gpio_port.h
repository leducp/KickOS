// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ESP32 GPIO (TRM v5.8, Registers 6.1 to 6.15). Bank 1 is GPIO32 to 39: three words above bank 0
// for the outputs and their enables, one word above it for the inputs.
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
        KOS_GPIO_PORT_OUT = 0x04,
        KOS_GPIO_PORT_SET = 0x08,
        KOS_GPIO_PORT_CLEAR = 0x0C,
        KOS_GPIO_PORT_ENABLE = 0x20,
        KOS_GPIO_PORT_ENABLE_SET = 0x24,
        KOS_GPIO_PORT_ENABLE_CLEAR = 0x28,
        KOS_GPIO_PORT_IN = 0x3C
    };

    static inline void kos_gpio_port_set(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_SET + 12u * bank, mask);
    }

    static inline void kos_gpio_port_clear(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_CLEAR + 12u * bank, mask);
    }

    static inline void kos_gpio_port_toggle(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        uint32_t const out = kos_gpio_reg_read(regs + KOS_GPIO_PORT_OUT + 12u * bank);
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_SET + 12u * bank, mask & ~out);
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_CLEAR + 12u * bank, mask & out);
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

    static inline void kos_gpio_port_output(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_ENABLE_SET + 12u * bank, mask);
    }

    static inline void kos_gpio_port_input(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_ENABLE_CLEAR + 12u * bank, mask);
    }

    // The outputs that drive a 1 now.
    static inline uint32_t kos_gpio_port_high(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)mask;
        return kos_gpio_reg_read(regs + KOS_GPIO_PORT_OUT + 12u * bank)
               & kos_gpio_reg_read(regs + KOS_GPIO_PORT_ENABLE + 12u * bank);
    }

#ifdef __cplusplus
}
#endif

#endif
