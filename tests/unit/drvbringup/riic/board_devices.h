// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A board device table for the RX72M in the shape the chip generator emits it: `/dev/i2c0` on
// RIIC1, SCL on P21 and SDA on P20, a two-pin row of another class, a `/dev/i2c1` on a block
// that is no RIIC and a `/dev/i2c2` on RIIC0.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_RIIC_BOARD_DEVICES_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_RIIC_BOARD_DEVICES_H

#include <stdint.h>
#include <string.h>

namespace kickos::rx::board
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

    inline constexpr device_pin i2c0_pins[] = {
        {0u, 17u, 0x30Fu, 0x200u, INPUT_SELECT_NONE},
        {0u, 16u, 0x30Fu, 0x200u, INPUT_SELECT_NONE},
    };

    inline constexpr device device_rows[] = {
        {"/dev/i2c0", "/raw/riic1", 0x00088320u, i2c0_pins, 2u, nullptr, 0u},
        {"/dev/spi0", "/raw/riic2", 0x00088320u, i2c0_pins, 2u, nullptr, 0u},
        {"/dev/i2c1", "/raw/sci2", 0x00088320u, i2c0_pins, 2u, nullptr, 0u},
        {"/dev/i2c2", "/raw/riic0", 0x00088320u, i2c0_pins, 2u, nullptr, 0u},
    };
    inline constexpr device const* devices = device_rows;
    inline constexpr uint32_t device_count = 4u;

    inline device const* device_named(char const* path)
    {
        if (strcmp(path, "/dev/i2c0") == 0)
        {
            return &devices[0];
        }
        if (strcmp(path, "/dev/spi0") == 0)
        {
            return &devices[1];
        }
        if (strcmp(path, "/dev/i2c1") == 0)
        {
            return &devices[2];
        }
        if (strcmp(path, "/dev/i2c2") == 0)
        {
            return &devices[3];
        }
        return nullptr;
    }
}

#endif
