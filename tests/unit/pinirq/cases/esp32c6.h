// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ESP32-C6 TRM v1.2, Registers 7.9 to 7.13. The status is what INT_TYPE detects (7.9), and the enable is
// between the status and the CPU's interrupt (7.12).

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_ESP32C6_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_ESP32C6_H

#include <stdint.h>

namespace
{
    constexpr uintptr_t GPIO = 0x60091000u;
    constexpr uintptr_t PIN0 = 0x74u;
    constexpr uintptr_t W1TC = 0x4Cu;
    constexpr uint32_t PINS = 31u;

    uintptr_t cpu_int(uint32_t)
    {
        return 0x5Cu;
    }

    uint32_t cpu_enable()
    {
        return 1u << 13;
    }

    bool latches_disabled()
    {
        return true;
    }

    void posture(uint32_t)
    {
    }
}

#include "esp.h"

Pin const ONE = {10u, 10u, 18};
Pin const TWO = {11u, 11u, 18};
Pin const FAR = {30u, 30u, 18};

#endif
