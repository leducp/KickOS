// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RP-008371-DS-1: 2.3.1.7 for the port, 2.19.2 and 2.19.6.3 for the words.

#ifndef KICKOS_TESTS_UNIT_GPIO_CASES_RP2040_H
#define KICKOS_TESTS_UNIT_GPIO_CASES_RP2040_H

#include "../gpio_case.h"

constexpr GpioCase CASE = {
    .window = "/raw/sio_gpio",
    .pins = {KICKOS_PIN_GPIO25, KICKOS_PIN_GPIO2},
    .elsewhere = NO_PIN,
    .bits = {0x2000000u, 0x4u},
    .width = 4,
    .set = {{}, {{0x14u, 0x2000000u}}},
    .clear = {{}, {{0x18u, 0x2000000u}}},
    .toggle = {{}, {{0x1Cu, 0x2000004u}}},
    .write = {{}, {{0x14u, 0x4u}, {0x18u, 0x2000000u}}},
    .levels = {{0x4u, 0x2000001u}},
    .read = 0x2000000u,
    .input_word = 0x25905u,
    .output_word = 0xB5B05u,
    .output_low_word = 0x75B05u,
    .release_word = 0x1Fu,
    .pulled_up = 0x26905u,
    .pulled_output = 0xB6B05u,
    .drained = WORD_NONE,
    .offer = {0xF, KOS_GPIO_CAN_OUTPUT | KOS_GPIO_SET_IS_ATOMIC | KOS_GPIO_TOGGLE_IS_ATOMIC},
    .input_only = NO_PIN,
};

#endif
