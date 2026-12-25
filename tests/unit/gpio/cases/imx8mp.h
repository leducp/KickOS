// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// IMX8MPRM Rev. 3: 8.3.5.1 for the port, 8.2.4.132 and 8.2.4.284 for the words.

#ifndef KICKOS_TESTS_UNIT_GPIO_CASES_IMX8MP_H
#define KICKOS_TESTS_UNIT_GPIO_CASES_IMX8MP_H

#include "../gpio_case.h"

constexpr GpioCase CASE = {
    .window = "/raw/gpio5",
    .pins = {KICKOS_PIN_UART1_RXD, KICKOS_PIN_UART1_TXD},
    .elsewhere = NO_PIN,
    .bits = {0x400000u, 0x800000u},
    .width = 4,
    .set = {{{0x0u, 0x1u}}, {{0x0u, 0x400001u}}},
    .clear = {{{0x0u, 0x400001u}}, {{0x0u, 0x1u}}},
    .toggle = {{{0x0u, 0x400001u}}, {{0x0u, 0x800001u}}},
    .write = {{{0x0u, 0x400001u}}, {{0x0u, 0x800001u}}},
    .output = {{{0x4u, 0x1u}}, {{0x4u, 0xC00001u}}},
    .input = {{{0x4u, 0xC00001u}}, {{0x4u, 0x1u}}},
    .levels = {{0x8u, 0x400001u}},
    .read = 0x400000u,
    .input_word = 0x35u,
    .output_word = 0x35u,
    .output_low_word = 0x35u,
    .release_word = 0x25u,
    .pulled_up = 0x5035u,
    .pulled_output = 0x5035u,
    .drained = 0x835u,
    .offer = {0x7, KOS_GPIO_CAN_OUTPUT | KOS_GPIO_CAN_OPEN_DRAIN},
    .drain = 0x800u,
    .regs = {.out = 0x00u, .direction = 0x04u},
    .input_only = NO_PIN,
};

#endif
