// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A board device table in the shape the chip generator emits it: `/dev/uart0` over /raw/uart2,
// and a `/dev/spi0` of another class.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_UARTFRONT_BOARD_DEVICES_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_UARTFRONT_BOARD_DEVICES_H

#include <stdint.h>

namespace kickos::testchip::board
{
    struct device
    {
        char const* name;
        char const* device;
    };

    inline constexpr device device_rows[] = {
        {"/dev/spi0", "/raw/spi0"},
        {"/dev/uart0", "/raw/uart2"},
    };
    inline constexpr device const* devices = device_rows;
    inline constexpr uint32_t device_count = 2u;
}

#endif
