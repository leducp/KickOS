// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A board device table for the XMC4800 in the shape the chip generator emits it: `/dev/spi0` on
// USIC0 channel 1, which lists no pin, and a `/dev/uart1` of another class over the same channel.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_USIC_BOARD_DEVICES_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_USIC_BOARD_DEVICES_H

#include <stdint.h>

namespace kickos::xmc::board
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
        device_pin const* pins;
        uint32_t pin_count;
        gpio_pin const* chip_selects;
        uint32_t chip_select_count;
    };

    inline constexpr uint32_t INPUT_SELECT_NONE = 0xFFFFFFFFu;

    inline constexpr device device_rows[] = {
        {"/dev/spi0", "/raw/usic0/ch1", nullptr, 0u, nullptr, 0u},
        {"/dev/uart1", "/raw/usic0/ch1", nullptr, 0u, nullptr, 0u},
    };
    inline constexpr device const* devices = device_rows;
    inline constexpr uint32_t device_count = 2u;
}

#endif
