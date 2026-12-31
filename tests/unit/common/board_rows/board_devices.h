// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The board rows the UART and USIC engines read under test, in the shape of a chip's generated
// <board_devices.h>: two uses of one UART, each on its own pins, a UART on each kind
// of SCI, one with TX alone, and an SPI device with no pins.

#ifndef KICKOS_TESTS_UNIT_COMMON_BOARD_ROWS_BOARD_DEVICES_H
#define KICKOS_TESTS_UNIT_COMMON_BOARD_ROWS_BOARD_DEVICES_H

#include <stdint.h>

namespace kickos::boardrows::board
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
    inline constexpr uint32_t PIN_NONE = 0xFFFFFFFFu;

    inline constexpr device_pin uart1_pins[] = {
        {5u, 0x1105u, 0u, INPUT_SELECT_NONE, "tx"},
        {6u, 0x1106u, 0u, INPUT_SELECT_NONE, "rx"},
        {7u, 0x1107u, 0u, INPUT_SELECT_NONE, "cts"},
    };
    inline constexpr device_pin uart2_pins[] = {
        {8u, 0x1108u, 0u, INPUT_SELECT_NONE, "tx"},
        {9u, 0x1109u, 0u, INPUT_SELECT_NONE, "rx"},
    };

    inline constexpr device_pin uart3_pins[] = {
        {10u, 0x110Au, 0u, INPUT_SELECT_NONE, "tx"},
    };

    inline constexpr device_pin spi0_chip_selects[] = {
        {PIN_NONE, 0u, 0u, INPUT_SELECT_NONE, "selo0"},
        {PIN_NONE, 3u, 0u, INPUT_SELECT_NONE, "selo3"},
    };

    inline constexpr device device_rows[] = {
        {"/dev/uart1", "/raw/wired", uart1_pins, 3u, nullptr, 0u},
        {"/dev/uart2", "/raw/wired", uart2_pins, 2u, nullptr, 0u},
        {"/dev/uart3", "/raw/sci1", uart3_pins, 1u, nullptr, 0u},
        {"/dev/uart4", "/raw/sci12", nullptr, 0u, nullptr, 0u},
        {"/dev/spi0", "/raw/usic0/ch1", nullptr, 0u, spi0_chip_selects, 2u},
    };
    inline constexpr device const* devices = device_rows;
    inline constexpr uint32_t device_count = 5u;
}

#endif
