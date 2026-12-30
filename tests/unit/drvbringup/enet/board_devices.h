// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A board with one Ethernet controller wired in three ways, one of them to a DP83825I too, in the shape kickos_compose
// emits.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_ENET_BOARD_DEVICES_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_ENET_BOARD_DEVICES_H

#include <stdint.h>

namespace kickos::testchip::board
{
    inline constexpr uint32_t INPUT_SELECT_NONE = 0xFFFFFFFFu;
    inline constexpr uint32_t PIN_NONE = 0xFFFFFFFFu;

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

    inline constexpr device_pin eth_pins[] = {
        {7u, 0x41u, 0u, INPUT_SELECT_NONE, nullptr},
        {9u, 0x42u, 0u, INPUT_SELECT_NONE, nullptr},
    };

    inline constexpr device device_rows[] = {
        {"/dev/eth0", "/raw/enet1", eth_pins, 2u, nullptr, 0u},
        {"/dev/eth1", "/raw/enet1", nullptr, 0u, nullptr, 0u},
        {"/dev/eth2", "/raw/enet2", nullptr, 0u, nullptr, 0u},
        {"/dev/spi0", "/raw/spi0", nullptr, 0u, nullptr, 0u},
        {"/dev/eth3", "/raw/enet1", nullptr, 0u, nullptr, 0u},
        {"/dev/eth4", "/raw/enet1", nullptr, 0u, nullptr, 0u},
    };
    inline constexpr device const* devices = device_rows;
    inline constexpr uint32_t device_count = 6u;

    enum class phy_mode : uint8_t
    {
        mii = 0,
        rmii = 1,
        rgmii = 2,
    };

    enum class phy_part : uint8_t
    {
        standard = 0,
        dp83825 = 1,
    };

    struct eth_port
    {
        char const* name;
        uint8_t phy_address;
        phy_mode mode;
        phy_part part;
    };

    inline constexpr eth_port eth_port_rows[] = {
        {"/dev/eth0", 5u, phy_mode::rmii, phy_part::standard},
        {"/dev/eth1", 5u, phy_mode::rgmii, phy_part::standard},
        {"/dev/eth2", 5u, phy_mode::mii, phy_part::standard},
        {"/dev/eth3", 5u, phy_mode::mii, phy_part::standard},
        {"/dev/eth4", 5u, phy_mode::rmii, phy_part::dp83825},
    };
    inline constexpr eth_port const* eth_ports = eth_port_rows;
    inline constexpr uint32_t eth_port_count = 5u;
}

#endif
