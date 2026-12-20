// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A board bus table for the RX72M in the shape the chip generator emits it: `i2c0` on RIIC1,
// SCL on P21 and SDA on P20, a two-pin row of another class over the same device, an `i2c1`
// on a block that is no RIIC and an `i2c2` on RIIC0.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_RIIC_BOARD_BUSES_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_RIIC_BOARD_BUSES_H

#include <stdint.h>
#include <string.h>

namespace kickos::rx::board
{
    struct gpio_pin
    {
        uint32_t port;
        uint32_t bit;
    };

    struct bus_pin
    {
        uint32_t port;
        uint32_t bit;
        uint32_t select;
        uint32_t release;
        uint32_t input_select;
    };

    struct bus
    {
        char const* name;
        char const* device;
        uintptr_t base;
        bus_pin const* pins;
        uint32_t pin_count;
        gpio_pin const* chip_selects;
        uint32_t chip_select_count;
    };

    inline constexpr uint32_t INPUT_SELECT_NONE = 0xFFFFFFFFu;

    inline constexpr bus_pin i2c0_pins[] = {
        {0u, 17u, 0x30Fu, 0x200u, INPUT_SELECT_NONE},
        {0u, 16u, 0x30Fu, 0x200u, INPUT_SELECT_NONE},
    };

    inline constexpr bus bus_rows[] = {
        {"i2c0", "/dev/riic1", 0x00088320u, i2c0_pins, 2u, nullptr, 0u},
        {"spi0", "/dev/riic1", 0x00088320u, i2c0_pins, 2u, nullptr, 0u},
        {"i2c1", "/dev/sci2", 0x00088320u, i2c0_pins, 2u, nullptr, 0u},
        {"i2c2", "/dev/riic0", 0x00088320u, i2c0_pins, 2u, nullptr, 0u},
    };
    inline constexpr bus const* buses = bus_rows;
    inline constexpr uint32_t bus_count = 4u;

    inline bus const* bus_named(char const* path)
    {
        if (strcmp(path, "/dev/i2c0") == 0)
        {
            return &buses[0];
        }
        if (strcmp(path, "/dev/spi0") == 0)
        {
            return &buses[1];
        }
        if (strcmp(path, "/dev/i2c1") == 0)
        {
            return &buses[2];
        }
        if (strcmp(path, "/dev/i2c2") == 0)
        {
            return &buses[3];
        }
        return nullptr;
    }
}

#endif
