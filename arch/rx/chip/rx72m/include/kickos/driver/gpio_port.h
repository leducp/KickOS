// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RX72M's ports, a byte each in every row of registers (R01UH0804EJ0120 Rev.1.20, 22.3.1 to 22.3.3).
// There is no register to set, clear or toggle a pin: each is a read and a write of its port.
// `bank` is the port.
//
// `regs` is the window of them all, and `mask` the pins of one port.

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
        KOS_GPIO_PORT_DIRECTION = 0x00,
        KOS_GPIO_PORT_OUT = 0x20,
        KOS_GPIO_PORT_IN = 0x40
    };

    static inline void kos_gpio_reg_change8(uintptr_t at, uint32_t mask, uint32_t value)
    {
        kos_gpio_reg_write8(at, (kos_gpio_reg_read8(at) & ~mask) | (value & mask));
    }

    static inline void kos_gpio_port_set(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        kos_gpio_reg_change8(regs + KOS_GPIO_PORT_OUT + bank, mask, mask);
    }

    static inline void kos_gpio_port_clear(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        kos_gpio_reg_change8(regs + KOS_GPIO_PORT_OUT + bank, mask, 0u);
    }

    static inline void kos_gpio_port_toggle(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        kos_gpio_reg_write8(regs + KOS_GPIO_PORT_OUT + bank, kos_gpio_reg_read8(regs + KOS_GPIO_PORT_OUT + bank) ^ mask);
    }

    static inline void kos_gpio_port_write(uintptr_t regs, uint32_t bank, uint32_t mask, uint32_t value)
    {
        kos_gpio_reg_change8(regs + KOS_GPIO_PORT_OUT + bank, mask, value);
    }

    static inline uint32_t kos_gpio_port_read(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)mask;
        return kos_gpio_reg_read8(regs + KOS_GPIO_PORT_IN + bank);
    }

    static inline void kos_gpio_port_output(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        kos_gpio_reg_change8(regs + KOS_GPIO_PORT_DIRECTION + bank, mask, mask);
    }

    static inline void kos_gpio_port_input(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        kos_gpio_reg_change8(regs + KOS_GPIO_PORT_DIRECTION + bank, mask, 0u);
    }

    // The outputs that drive a 1 now.
    static inline uint32_t kos_gpio_port_high(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)mask;
        return kos_gpio_reg_read8(regs + KOS_GPIO_PORT_OUT + bank) & kos_gpio_reg_read8(regs + KOS_GPIO_PORT_DIRECTION + bank);
    }

#ifdef __cplusplus
}
#endif

#endif
