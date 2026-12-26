// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ESP32 TRM v5.8, Registers 6.18, 6.21 and 6.22 to 6.30: GPIO32 to 39 are a second bank, and each CPU has
// its own interrupt registers and enable. Register 6.16 asks for the enable "to be set to 1" and does not
// say whether the status latches without it, so the model does it either way.

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_ESP32_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_ESP32_H

#include <kickos/arch/arch.h>

#include <stdint.h>

#define MODEL_VARIANTS 4

namespace
{
    constexpr uintptr_t GPIO = 0x3FF44000u;
    constexpr uintptr_t PIN0 = 0x88u;
    constexpr uintptr_t W1TC = 0x4Cu;
    constexpr uint32_t PINS = 40u;
    int g_cpu = 0; // 0 is the PRO CPU, 1 the APP CPU
    bool g_latches_disabled = false;

    uintptr_t cpu_int(uint32_t bank)
    {
        constexpr uintptr_t OF[2][2] = {{0x68u, 0x7Cu}, {0x60u, 0x74u}};
        return OF[g_cpu][bank];
    }

    uint32_t cpu_enable()
    {
        if (g_cpu == 0)
        {
            return 1u << 15;
        }
        return 1u << 13;
    }

    bool latches_disabled()
    {
        return g_latches_disabled;
    }

    void posture(uint32_t variant)
    {
        g_cpu = static_cast<int>(variant & 1u);
        g_latches_disabled = (variant & 2u) != 0u;
    }
}

extern "C" int arch_irq_line_core(int line)
{
    return line == 27 and g_cpu == 1;
}

#include "esp.h"

Pin const ONE = {18u, 18u, 27};
Pin const TWO = {19u, 19u, 27};
Pin const FAR = {33u, 33u, 27};

#endif
