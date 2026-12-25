// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// <kickos/driver/gpio_reg.h> with each access handed to the test, which answers it as memory or as the
// chip's registers.

#ifndef KICKOS_TESTS_UNIT_GPIO_MODEL_KICKOS_DRIVER_GPIO_REG_H
#define KICKOS_TESTS_UNIT_GPIO_MODEL_KICKOS_DRIVER_GPIO_REG_H

#include <stdint.h>

extern "C" void gpio_test_write(uintptr_t at, uint32_t value, uint32_t width);
extern "C" uint32_t gpio_test_read(uintptr_t at, uint32_t width);

static inline void kos_gpio_reg_write(uintptr_t at, uint32_t value)
{
    gpio_test_write(at, value, 4u);
}

static inline uint32_t kos_gpio_reg_read(uintptr_t at)
{
    return gpio_test_read(at, 4u);
}

static inline void kos_gpio_reg_write8(uintptr_t at, uint32_t value)
{
    gpio_test_write(at, value, 1u);
}

static inline uint32_t kos_gpio_reg_read8(uintptr_t at)
{
    return gpio_test_read(at, 1u);
}

static inline void kos_gpio_reg_change(uintptr_t at, uint32_t mask, uint32_t value)
{
    kos_gpio_reg_write(at, (kos_gpio_reg_read(at) & ~mask) | (value & mask));
}

#endif
