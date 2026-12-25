// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The K64F GPIO base spi_dspi.cc names and the buffer dspi_stall.cc hands it for DSPI0's window,
// forced ahead of every include of drv_dspi_stall's sources: the MK64F's own
// chip_mmap.h states bus addresses, and both bases are host buffers here.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_DSPI_MMAP_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_DSPI_MMAP_H

#include <stdint.h>

namespace kickos::mk64f::mmap
{
    alignas(64) inline uint32_t g_dspi0_window[0x100u / 4u];
    alignas(64) inline uint32_t g_gpio_ports[0x140u / 4u]; // ports A to E
    inline uintptr_t const DSPI0_BASE = reinterpret_cast<uintptr_t>(g_dspi0_window);
    inline uintptr_t const GPIOA_BASE = reinterpret_cast<uintptr_t>(g_gpio_ports);
    constexpr uintptr_t GPIO_STRIDE = 0x40u;
}

#endif
