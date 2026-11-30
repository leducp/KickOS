// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The i.MX 8M Plus base <wdog.h> names (platform/imx8mp/chip.yaml).

#ifndef KICKOS_TESTS_UNIT_IMX8MPWDOG_IMX8MP_MMAP_H
#define KICKOS_TESTS_UNIT_IMX8MPWDOG_IMX8MP_MMAP_H

#include <stdint.h>

namespace kickos::imx8mp::mmap
{
    constexpr uintptr_t WDOG1_BASE = 0x30280000u;
    constexpr uintptr_t WDOG2_BASE = 0x30290000u;
    constexpr uintptr_t WDOG3_BASE = 0x302A0000u;
    constexpr uintptr_t UART2_BASE = 0x30890000u;
}

#endif
