// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RP-008371-DS-1, 2.19.6.1.

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_RP2040_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_RP2040_H

#include <stdint.h>

namespace
{
    constexpr uintptr_t IO_BANK0 = 0x40014000u;
    constexpr uintptr_t INTR0 = 0xF0u;
    constexpr uintptr_t INTE0 = 0x100u;
    constexpr uintptr_t INTS0 = 0x120u;
    constexpr uintptr_t CORE_STRIDE = 0x30u;
}

#include "rp2xxx.h"

Pin const ONE = {14u, 14u, 13};
Pin const TWO = {15u, 15u, 13};
Pin const FAR = {28u, 28u, 13};

#endif
