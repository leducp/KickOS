// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Atmel-11057: 31.7 for the port, 31.5.1 to 31.5.6 for the words.

#ifndef KICKOS_TESTS_UNIT_GPIO_CASES_SAM3X8E_H
#define KICKOS_TESTS_UNIT_GPIO_CASES_SAM3X8E_H

#include "../gpio_case.h"

constexpr GpioCase CASE = {
    .window = "/raw/pio_data/1",
    .pins = {KICKOS_PIN_PB27, KICKOS_PIN_PB4},
    .elsewhere = KICKOS_PIN_PA8,
    .bits = {0x8000000u, 0x10u},
    .width = 4,
    .set = {{}, {{0x10u, 0x8000000u}}},
    .clear = {{}, {{0x14u, 0x8000000u}}},
    .toggle = {{{0x18u, 0x8000001u}}, {{0x18u, 0x8000001u}, {0x10u, 0x10u}, {0x14u, 0x8000000u}}},
    .write = {{}, {{0x10u, 0x10u}, {0x14u, 0x8000000u}}},
    .levels = {{0x1Cu, 0x8000001u}},
    .read = 0x8000000u,
    .input_word = 0x1u,
    .output_word = 0x100u,
    .output_low_word = 0x80u,
    .release_word = 0x1u,
    .pulled_up = 0x1u,
    .pulled_output = 0x100u,
    .drained = 0x120u,
    .offer = {0x3, KOS_GPIO_CAN_OUTPUT | KOS_GPIO_CAN_OPEN_DRAIN | KOS_GPIO_SET_IS_ATOMIC},
    .input_only = NO_PIN,
};

#endif
