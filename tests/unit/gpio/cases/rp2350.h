// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RP-008373-DS-2: 3.1.11 for the port, 9.4 and 9.11.3 for the words. The pins are the upper bank's.

#ifndef KICKOS_TESTS_UNIT_GPIO_CASES_RP2350_H
#define KICKOS_TESTS_UNIT_GPIO_CASES_RP2350_H

#include "../gpio_case.h"

constexpr GpioCase CASE = {
    .window = "/raw/sio_gpio",
    .pins = {KICKOS_PIN_GPIO33, KICKOS_PIN_GPIO40},
    .elsewhere = KICKOS_PIN_GPIO17,
    .bits = {0x2u, 0x100u},
    .width = 4,
    .set = {{}, {{0x1Cu, 0x2u}}},
    .clear = {{}, {{0x24u, 0x2u}}},
    .toggle = {{}, {{0x2Cu, 0x102u}}},
    .write = {{}, {{0x1Cu, 0x100u}, {0x24u, 0x2u}}},
    .levels = {{0x8u, 0x3u}},
    .read = 0x2u,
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
