// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One access to a GPIO register, for the <kickos/driver/gpio_port.h> of each chip.

#ifndef KICKOS_DRIVER_GPIO_REG_H
#define KICKOS_DRIVER_GPIO_REG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    static inline void kos_gpio_reg_write(uintptr_t at, uint32_t value)
    {
        *(uint32_t volatile*)at = value;
    }

    static inline uint32_t kos_gpio_reg_read(uintptr_t at)
    {
        return *(uint32_t volatile const*)at;
    }

    static inline void kos_gpio_reg_write8(uintptr_t at, uint32_t value)
    {
        *(uint8_t volatile*)at = (uint8_t)value;
    }

    static inline uint32_t kos_gpio_reg_read8(uintptr_t at)
    {
        return *(uint8_t volatile const*)at;
    }

    // A read, then a write of what it read with the bits of `mask` taken from `value`.
    static inline void kos_gpio_reg_change(uintptr_t at, uint32_t mask, uint32_t value)
    {
        kos_gpio_reg_write(at, (kos_gpio_reg_read(at) & ~mask) | (value & mask));
    }

#ifdef __cplusplus
}
#endif

#endif
