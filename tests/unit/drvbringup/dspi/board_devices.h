// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// frdmk64f's generated device table, in the shape the chip generator emits it: DSPI0 with one
// GPIO chip select on PTC4. The base is the host buffer dspi_mmap.h names, so the table is not
// constexpr here.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_DSPI_BOARD_DEVICES_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_DSPI_BOARD_DEVICES_H

#include <stdint.h>

namespace kickos::mk64f::board
{
    struct gpio_pin
    {
        uint32_t port;
        uint32_t bit;
    };

    struct device_pin
    {
        uint32_t port;
        uint32_t bit;
        uint32_t select;
        uint32_t release;
        uint32_t input_select;
    };

    struct device
    {
        char const* name;
        char const* device;
        uintptr_t base;
        device_pin const* pins;
        uint32_t pin_count;
        gpio_pin const* chip_selects;
        uint32_t chip_select_count;
    };

    inline constexpr uint32_t INPUT_SELECT_NONE = 0xFFFFFFFFu;

    inline constexpr device_pin spi0_pins[] = {
        {3u, 1u, 2u, 0u, INPUT_SELECT_NONE},
        {3u, 2u, 2u, 0u, INPUT_SELECT_NONE},
        {3u, 3u, 2u, 0u, INPUT_SELECT_NONE},
    };
    inline constexpr gpio_pin spi0_chip_selects[] = {
        {2u, 4u},
    };

    inline device const device_rows[] = {
        {"/dev/spi0", "/raw/dspi0", mmap::DSPI0_BASE, spi0_pins, 3u, spi0_chip_selects, 1u},
    };
    inline device const* const devices = device_rows;
    inline constexpr uint32_t device_count = 1u;
}

#endif
