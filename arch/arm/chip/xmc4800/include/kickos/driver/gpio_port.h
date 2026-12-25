// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// An XMC4800 port (Reference Manual V1.3, 26.8.5 and 26.8.6, Table 26-7). Pn_OMR sets a pin by its bit,
// clears it by the bit 16 above, and toggles it by both, all in one write.
// The word kos_pinmux_set takes carries the direction, so nothing here sets it.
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
        KOS_GPIO_PORT_MODIFY = 0x04,
        KOS_GPIO_PORT_IN = 0x24
    };

    static inline void kos_gpio_port_set(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_MODIFY, mask);
    }

    static inline void kos_gpio_port_clear(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_MODIFY, mask << 16);
    }

    static inline void kos_gpio_port_toggle(uintptr_t regs, uint32_t bank, uint32_t mask)
    {
        (void)bank;
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_MODIFY, (mask << 16) | mask);
    }

    static inline void kos_gpio_port_write(uintptr_t regs, uint32_t bank, uint32_t mask, uint32_t value)
    {
        (void)bank;
        kos_gpio_reg_write(regs + KOS_GPIO_PORT_MODIFY, ((mask & ~value) << 16) | (mask & value));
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
