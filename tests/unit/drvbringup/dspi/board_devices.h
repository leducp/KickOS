// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// frdmk64f's generated device table, in the shape the chip generator emits it: DSPI0 with one
// GPIO chip select on PTC4, and a second bus over DSPI2 with its chip select on PTB20.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_DSPI_BOARD_DEVICES_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_DSPI_BOARD_DEVICES_H

#include <stdint.h>

namespace kickos::mk64f::board
{
    struct device_pin
    {
        uint32_t pin;
        uint32_t select;
        uint32_t release;
        uint32_t input_select;
        char const* role;
    };

    struct device
    {
        char const* name;
        char const* device;
        device_pin const* pins;
        uint32_t pin_count;
        device_pin const* chip_selects;
        uint32_t chip_select_count;
    };

    inline constexpr uint32_t INPUT_SELECT_NONE = 0xFFFFFFFFu;

    inline constexpr device_pin spi0_pins[] = {
        {97u, 0x200u, 0u, INPUT_SELECT_NONE, nullptr},
        {98u, 0x200u, 0u, INPUT_SELECT_NONE, nullptr},
        {99u, 0x200u, 0u, INPUT_SELECT_NONE, nullptr},
    };
    inline constexpr device_pin spi0_chip_selects[] = {
        {68u, 0x3u, 0x0u, INPUT_SELECT_NONE, nullptr}, // pull up
    };

    inline constexpr device_pin spi2_chip_selects[] = {
        {52u, 0x0u, 0x0u, INPUT_SELECT_NONE, nullptr},
    };

    inline constexpr device device_rows[] = {
        {"/dev/spi0", "/raw/dspi0", spi0_pins, 3u, spi0_chip_selects, 1u},
        {"/dev/uart9", "/raw/dspi0", nullptr, 0u, nullptr, 0u},
        {"/dev/spi2", "/raw/dspi2", nullptr, 0u, spi2_chip_selects, 1u},
    };
    inline constexpr device const* devices = device_rows;
    inline constexpr uint32_t device_count = 3u;
}

#endif
