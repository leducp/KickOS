// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// IMXRT1060RM Rev. 3, 12.6.1 and Table 4-2.

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_IMXRT1062_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_IMXRT1062_H

#include <stdint.h>

namespace
{
    constexpr uintptr_t PORT1 = 0x401B8000u;
    constexpr uintptr_t STRIDE = 0x4000u;
    constexpr uint32_t PORTS = 4u;
    constexpr int LINE1 = 80;
}

#include "imx.h"

Pin const ONE = {2u * 32u + 3u, 2u * 32u + 3u, 82};   // GPIO2 3
Pin const TWO = {2u * 32u + 15u, 2u * 32u + 15u, 82}; // GPIO2 15
Pin const FAR = {4u * 32u + 16u, 4u * 32u + 16u, 87}; // GPIO4 16

#endif
