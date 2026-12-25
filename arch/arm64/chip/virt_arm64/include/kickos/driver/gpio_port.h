// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The PL061 of QEMU's `virt` (Arm PrimeCell GPIO PL061 TRM, DDI 0190, GPIODATA and GPIODIR). An access
// to the data reaches the pins whose bits are set in its address, bits [9:2], and leaves the others.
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
        KOS_GPIO_PORT_DATA = 0x000,
        KOS_GPIO_PORT_DIRECTION = 0x400
    };

    static inline void kos_gpio_port_set(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_DATA + (mask << 2), mask);
    }

    static inline void kos_gpio_port_clear(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_DATA + (mask << 2), 0u);
    }

    static inline void kos_gpio_port_toggle(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        uintptr_t const data = regs + KOS_GPIO_PORT_DATA + (mask << 2);
        kos_gpio_reg_write(data, ~kos_gpio_reg_read(data) & mask);
    }

    static inline void kos_gpio_port_write(uintptr_t regs, uint32_t bank, uint32_t mask, uint32_t value)
    {
        (void)bank;
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_DATA + (mask << 2), value & mask);
    }

    static inline uint32_t kos_gpio_port_read(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        return kos_gpio_reg_read(regs + KOS_GPIO_PORT_DATA + (mask << 2));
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
        return kos_gpio_reg_read(regs + KOS_GPIO_PORT_DATA + (mask << 2)) & kos_gpio_reg_read(regs + KOS_GPIO_PORT_DIRECTION);
    }

#ifdef __cplusplus
}
#endif

#endif
