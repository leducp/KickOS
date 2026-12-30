// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Reference Manual V1.3: 26.8.5 and 26.8.6 for the port, Tables 26-5 and 26-6 for the words.

#ifndef KICKOS_TESTS_UNIT_GPIO_CASES_XMC4800_H
#define KICKOS_TESTS_UNIT_GPIO_CASES_XMC4800_H

#include "../gpio_case.h"

constexpr GpioCase CASE = {
    .window = "/raw/port/5",
    .pins = {KICKOS_PIN_P5_8, KICKOS_PIN_P5_1},
    .elsewhere = KICKOS_PIN_P1_1,
    .bits = {0x100u, 0x2u},
    .width = 4,
    .set = {{}, {{0x4u, 0x100u}}},
    .clear = {{}, {{0x4u, 0x1000000u}}},
    .toggle = {{}, {{0x4u, 0x1020102u}}},
    .write = {{}, {{0x4u, 0x1000002u}}},
    .levels = {{0x24u, 0x101u}},
    .read = 0x100u,
    .input_word = 0x0u,
    .output_word = 0x410u,
    .output_low_word = 0x210u,
    .release_word = 0x800u,
    .pulled_up = 0x2u,
    .pulled_output = WORD_NONE,
    .drained = 0x418u,
    .offer = {0x7, KOS_GPIO_CAN_OUTPUT | KOS_GPIO_CAN_OPEN_DRAIN | KOS_GPIO_SET_IS_ATOMIC | KOS_GPIO_TOGGLE_IS_ATOMIC},
    .input_only = KICKOS_PIN_P14_0,
};

#endif
