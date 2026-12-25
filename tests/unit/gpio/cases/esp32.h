// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// TRM v5.8: Registers 6.1 to 6.15 for the port, 6.30 and 6.34 for the words. The pins are the upper bank's.

#ifndef KICKOS_TESTS_UNIT_GPIO_CASES_ESP32_H
#define KICKOS_TESTS_UNIT_GPIO_CASES_ESP32_H

#include "../gpio_case.h"

constexpr GpioCase CASE = {
    .window = "/raw/gpio",
    .pins = {KICKOS_PIN_GPIO32, KICKOS_PIN_GPIO33},
    .elsewhere = KICKOS_PIN_GPIO2,
    .bits = {0x1u, 0x2u},
    .width = 4,
    .set = {{}, {{0x14u, 0x1u}}},
    .clear = {{}, {{0x18u, 0x1u}}},
    .toggle = {{{0x10u, 0x41u}}, {{0x10u, 0x41u}, {0x14u, 0x2u}, {0x18u, 0x1u}}},
    .write = {{}, {{0x14u, 0x2u}, {0x18u, 0x1u}}},
    .output = {{}, {{0x30u, 0x3u}}},
    .input = {{}, {{0x34u, 0x3u}}},
    .levels = {{0x40u, 0x41u}},
    .read = 0x1u,
    .input_word = 0x2A00u,
    .output_word = 0x2A00u,
    .output_low_word = 0x2A00u,
    .release_word = 0x2800u,
    .pulled_up = 0x2B00u,
    .pulled_output = 0x2B00u,
    .drained = 0x2A01u,
    .offer = {0x7, KOS_GPIO_CAN_OUTPUT | KOS_GPIO_CAN_OPEN_DRAIN | KOS_GPIO_SET_IS_ATOMIC},
    .drain = 0x1u,
    .regs = {.out = 0x10u, .set = 0x14u, .clear = 0x18u, .direction = 0x2Cu, .output = 0x30u, .input = 0x34u},
    .input_only = KICKOS_PIN_GPIO34,
};

#endif
