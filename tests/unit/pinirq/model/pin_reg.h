// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// <pin_reg.h> with each access handed to the test's model of the chip.

#ifndef KICKOS_TESTS_UNIT_PINIRQ_MODEL_PIN_REG_H
#define KICKOS_TESTS_UNIT_PINIRQ_MODEL_PIN_REG_H

#include <stdint.h>

namespace kickos::pinreg
{
    uint32_t read(uintptr_t at);
    void write(uintptr_t at, uint32_t value);
    uint32_t read8(uintptr_t at);
    void write8(uintptr_t at, uint32_t value);

    inline void change(uintptr_t at, uint32_t mask, uint32_t value)
    {
        write(at, (read(at) & ~mask) | (value & mask));
    }

    inline void settle()
    {
    }
}

#endif
