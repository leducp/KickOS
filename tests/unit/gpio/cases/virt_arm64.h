// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The PL061: the data at an address whose bits [9:2] are the pins, the direction at 0x400.

#ifndef KICKOS_TESTS_UNIT_GPIO_CASES_VIRT_ARM64_H
#define KICKOS_TESTS_UNIT_GPIO_CASES_VIRT_ARM64_H

#include "../gpio_case.h"

constexpr GpioCase CASE = {
    .window = "/raw/gpio",
    .pins = {KICKOS_PIN_GPIO0, KICKOS_PIN_GPIO1},
    .elsewhere = NO_PIN,
    .bits = {0x1u, 0x2u},
    .width = 4,
    .set = {{}, {{0x4u, 0x1u}}},
    .clear = {{{0x4u, 0x1u}}, {{0x4u, 0x0u}}},
    .toggle = {{{0xCu, 0x1u}}, {{0xCu, 0x2u}}},
    .write = {{}, {{0xCu, 0x2u}}},
    .output = {{{0x400u, 0x80u}}, {{0x400u, 0x83u}}},
    .input = {{{0x400u, 0x83u}}, {{0x400u, 0x80u}}},
    .levels = {{0xCu, 0x1u}},
    .read = 0x1u,
    .input_word = 0x0u,
    .output_word = 0x0u,
    .output_low_word = 0x0u,
    .release_word = 0x0u,
    .pulled_up = WORD_NONE,
    .pulled_output = WORD_NONE,
    .drained = WORD_NONE,
    .offer = {0x1, KOS_GPIO_CAN_OUTPUT | KOS_GPIO_SET_IS_ATOMIC},
    .drain = 0u,
    .regs = {.direction = 0x400u, .masked = true},
    .input_only = NO_PIN,
};

#endif
