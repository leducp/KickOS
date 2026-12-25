// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// TRM v1.2: Registers 7.1 to 7.8 for the port, 7.13 and 7.20 for the words.

#ifndef KICKOS_TESTS_UNIT_GPIO_CASES_ESP32C6_H
#define KICKOS_TESTS_UNIT_GPIO_CASES_ESP32C6_H

#include "../gpio_case.h"

constexpr GpioCase CASE = {
    .window = "/raw/gpio",
    .pins = {KICKOS_PIN_GPIO10, KICKOS_PIN_GPIO4},
    .elsewhere = NO_PIN,
    .bits = {0x400u, 0x10u},
    .width = 4,
    .set = {{}, {{0x8u, 0x400u}}},
    .clear = {{}, {{0xCu, 0x400u}}},
    .toggle = {{{0x4u, 0x401u}}, {{0x4u, 0x401u}, {0x8u, 0x10u}, {0xCu, 0x400u}}},
    .write = {{}, {{0x8u, 0x10u}, {0xCu, 0x400u}}},
    .output = {{}, {{0x24u, 0x410u}}},
    .input = {{}, {{0x28u, 0x410u}}},
    .levels = {{0x3Cu, 0x401u}},
    .read = 0x400u,
    .input_word = 0x80801A00u,
    .output_word = 0x80801A00u,
    .output_low_word = 0x80801A00u,
    .release_word = 0x80801800u,
    .pulled_up = 0x80801B00u,
    .pulled_output = 0x80801B00u,
    .drained = 0x80801A01u,
    .offer = {0x7, KOS_GPIO_CAN_OUTPUT | KOS_GPIO_CAN_OPEN_DRAIN | KOS_GPIO_SET_IS_ATOMIC},
    .drain = 0x1u,
    .regs = {.out = 0x04u, .set = 0x08u, .clear = 0x0Cu, .direction = 0x20u, .output = 0x24u, .input = 0x28u},
    .input_only = NO_PIN,
};

#endif
