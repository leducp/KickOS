// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// IMX8MPRM Rev. 3, 8.3.5.1 and Table 7-1, whose interrupt n is line 32 + n of the A53's controller.

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_IMX8MP_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_IMX8MP_H

#include <stdint.h>

namespace
{
    constexpr uintptr_t PORT1 = 0x30200000u;
    constexpr uintptr_t STRIDE = 0x10000u;
    constexpr uint32_t PORTS = 5u;
    constexpr int LINE1 = 32 + 64;
}

#include "imx.h"

Pin const ONE = {5u * 32u + 22u, 5u * 32u + 22u, 32 + 73}; // UART1_RXD
Pin const TWO = {5u * 32u + 29u, 5u * 32u + 29u, 32 + 73}; // UART4_TXD
Pin const FAR = {1u * 32u + 4u, 1u * 32u + 4u, 32 + 64};

#endif
