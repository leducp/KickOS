// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// R01UH0804EJ0120 Rev.1.20: 22.3.1 to 22.3.3 for the ports, 22.3.4 to 22.3.9 for the words.

#ifndef KICKOS_TESTS_UNIT_GPIO_CASES_RX72M_H
#define KICKOS_TESTS_UNIT_GPIO_CASES_RX72M_H

#include "../gpio_case.h"

constexpr GpioCase CASE = {
    .window = "/raw/port",
    .pins = {KICKOS_PIN_P80, KICKOS_PIN_P83},
    .elsewhere = KICKOS_PIN_P90,
    .bits = {0x1u, 0x8u},
    .width = 1,
    .set = {{{0x28u, 0x80u}}, {{0x28u, 0x81u}}},
    .clear = {{{0x28u, 0x81u}}, {{0x28u, 0x80u}}},
    .toggle = {{{0x28u, 0x81u}}, {{0x28u, 0x88u}}},
    .write = {{{0x28u, 0x81u}}, {{0x28u, 0x88u}}},
    .output = {{{0x8u, 0x80u}}, {{0x8u, 0x89u}}},
    .input = {{{0x8u, 0x89u}}, {{0x8u, 0x80u}}},
    .levels = {{0x48u, 0x81u}, {0x49u, 0xFFu}},
    .read = 0x1u,
    .input_word = 0x200u,
    .output_word = 0x200u,
    .output_low_word = 0x200u,
    .release_word = 0x200u,
    .pulled_up = 0xA00u,
    .pulled_output = 0xA00u,
    .drained = 0x600u,
    .offer = {0x3, KOS_GPIO_CAN_OUTPUT | KOS_GPIO_CAN_OPEN_DRAIN},
    .drain = 0x400u,
    .regs = {.out = 0x28u, .direction = 0x08u},
    .input_only = NO_PIN,
};

#endif
