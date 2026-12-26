// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RP-008373-DS-2, 9.11.1.

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_RP2350_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_RP2350_H

#include <stdint.h>

namespace
{
    constexpr uintptr_t IO_BANK0 = 0x40028000u;
    constexpr uintptr_t INTR0 = 0x230u;
    constexpr uintptr_t INTE0 = 0x248u;
    constexpr uintptr_t INTS0 = 0x278u;
    constexpr uintptr_t CORE_STRIDE = 0x48u;
}

#include "rp2xxx.h"

Pin const ONE = {6u, 6u, 21};
Pin const TWO = {17u, 17u, 21};
Pin const FAR = {47u, 47u, 21};

#endif
