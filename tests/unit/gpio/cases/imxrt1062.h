// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// IMXRT1060RM Rev. 3: 12.6.1 for the port, 11.6.91 and 11.6.170 for the words.

#ifndef KICKOS_TESTS_UNIT_GPIO_CASES_IMXRT1062_H
#define KICKOS_TESTS_UNIT_GPIO_CASES_IMXRT1062_H

#include "../gpio_case.h"

constexpr GpioCase CASE = {
    .window = "/raw/gpio2",
    .pins = {KICKOS_PIN_GPIO_B0_03, KICKOS_PIN_GPIO_B0_02},
    .elsewhere = KICKOS_PIN_GPIO_AD_B0_02,
    .bits = {0x8u, 0x4u},
    .width = 4,
    .set = {{}, {{0x84u, 0x8u}}},
    .clear = {{}, {{0x88u, 0x8u}}},
    .toggle = {{}, {{0x8Cu, 0xCu}}},
    .write = {{}, {{0x84u, 0x4u}, {0x88u, 0x8u}}},
    .output = {{{0x4u, 0x1u}}, {{0x4u, 0xDu}}},
    .input = {{{0x4u, 0xDu}}, {{0x4u, 0x1u}}},
    .levels = {{0x8u, 0x9u}},
    .read = 0x8u,
    .input_word = 0x25B5u,
    .output_word = 0x25B5u,
    .output_low_word = 0x25B5u,
    .release_word = 0x5u,
    .pulled_up = 0x465B5u,
    .pulled_output = 0x465B5u,
    .drained = 0x35B5u,
    .offer = {0x3F, KOS_GPIO_CAN_OUTPUT | KOS_GPIO_CAN_OPEN_DRAIN | KOS_GPIO_SET_IS_ATOMIC | KOS_GPIO_TOGGLE_IS_ATOMIC},
    .drain = 0x1000u,
    .regs = {.out = 0x00u, .set = 0x84u, .clear = 0x88u, .direction = 0x04u},
    .input_only = NO_PIN,
};

#endif
