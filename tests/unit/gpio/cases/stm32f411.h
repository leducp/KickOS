// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RM0383 Rev 4: 2.3.3, 8.4.5 and 8.4.6 for the port, 8.4.1 to 8.4.4 for the words.

#ifndef KICKOS_TESTS_UNIT_GPIO_CASES_STM32F411_H
#define KICKOS_TESTS_UNIT_GPIO_CASES_STM32F411_H

#include "../gpio_case.h"

constexpr GpioCase CASE = {
    .window = "/raw/gpio_data/3",
    .pins = {KICKOS_PIN_PD12, KICKOS_PIN_PD13},
    .elsewhere = KICKOS_PIN_PA5,
    .bits = {0x1000u, 0x2000u},
    .width = 4,
    .set = {{}, {{0xB0u, 0x1u}}},
    .clear = {{{0xB0u, 0x1u}}, {{0xB0u, 0x0u}}},
    .toggle = {{{0xB0u, 0x1u}}, {{0xB0u, 0x0u}, {0xB4u, 0x1u}}},
    .write = {{{0xB0u, 0x1u}}, {{0xB0u, 0x0u}, {0xB4u, 0x1u}}},
    .levels = {{0x30u, 0x1u}, {0x0u, 0x1u}},
    .read = 0x1000u,
    .input_word = 0x0u,
    .output_word = 0x101u,
    .output_low_word = 0x4001u,
    .release_word = 0x0u,
    .pulled_up = 0x1000u,
    .pulled_output = 0x1101u,
    .drained = 0x301u,
    .offer = {0x7, KOS_GPIO_CAN_OUTPUT | KOS_GPIO_CAN_OPEN_DRAIN | KOS_GPIO_SET_IS_ATOMIC},
    .input_only = NO_PIN,
};

#endif
