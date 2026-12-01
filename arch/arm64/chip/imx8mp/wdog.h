// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The i.MX 8M Plus watchdogs' power-down counter: which WDOGs the kernel disables it on at boot,
// and which bases arch_periph_enable disables it on for their holder.

#ifndef KICKOS_ARCH_ARM64_CHIP_IMX8MP_WDOG_H
#define KICKOS_ARCH_ARM64_CHIP_IMX8MP_WDOG_H

#include <kickos/chip_mmap.h>

#include <stdint.h>

namespace kickos::imx8mp::wdog
{
    constexpr uintptr_t WMCR = 0x8u;

    // WDOG2 is the TrustZone watchdog: the kernel leaves it to whoever is granted it.
    constexpr uintptr_t AT_BOOT[] = {mmap::WDOG1_BASE, mmap::WDOG3_BASE};

    constexpr bool is_wdog(uintptr_t base)
    {
        return base == mmap::WDOG1_BASE or base == mmap::WDOG2_BASE or base == mmap::WDOG3_BASE;
    }
}

#endif
