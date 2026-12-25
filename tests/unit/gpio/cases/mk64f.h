// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// K64P144M120SF5RM Rev. 5: 55.2.2 to 55.2.6 for the port, 11.5.1 for the words.

#ifndef KICKOS_TESTS_UNIT_GPIO_CASES_MK64F_H
#define KICKOS_TESTS_UNIT_GPIO_CASES_MK64F_H

#include "../gpio_case.h"

constexpr GpioCase CASE = {
    .window = "/raw/gpio/1",
    .pins = {KICKOS_PIN_PTB21, KICKOS_PIN_PTB18},
    .elsewhere = KICKOS_PIN_PTC4,
    .bits = {0x200000u, 0x40000u},
    .width = 4,
    .set = {{}, {{0x4u, 0x200000u}}},
    .clear = {{}, {{0x8u, 0x200000u}}},
    .toggle = {{}, {{0xCu, 0x240000u}}},
    .write = {{}, {{0x4u, 0x40000u}, {0x8u, 0x200000u}}},
    .output = {{{0x14u, 0x1u}}, {{0x14u, 0x240001u}}},
    .input = {{{0x14u, 0x240001u}}, {{0x14u, 0x1u}}},
    .levels = {{0x10u, 0x200001u}},
    .read = 0x200000u,
    .input_word = 0x100u,
    .output_word = 0x100u,
    .output_low_word = 0x100u,
    .release_word = 0x0u,
    .pulled_up = 0x103u,
    .pulled_output = 0x103u,
    .drained = 0x120u,
    .offer = {0x7, KOS_GPIO_CAN_OUTPUT | KOS_GPIO_CAN_OPEN_DRAIN | KOS_GPIO_SET_IS_ATOMIC | KOS_GPIO_TOGGLE_IS_ATOMIC},
    .drain = 0x20u,
    .regs = {.out = 0x00u, .set = 0x04u, .clear = 0x08u, .direction = 0x14u},
    .input_only = NO_PIN,
};

#endif
