// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// CV1800B/CV1801B preliminary datasheet, 12.5.5: GPIO_SWPORTA_DR 000h, GPIO_SWPORTA_DDR 004h and
// GPIO_EXT_PORTA 050h. The words: CV180xb-Pinout-v1.xlsx, sheets 1 and 3.

#ifndef KICKOS_TESTS_UNIT_GPIO_CASES_CV1800B_H
#define KICKOS_TESTS_UNIT_GPIO_CASES_CV1800B_H

#include "../gpio_case.h"

constexpr GpioCase CASE = {
    .window = "/raw/gpio0",
    .pins = {KICKOS_PIN_SD0_PWR_EN, KICKOS_PIN_SPK_EN},
    .elsewhere = KICKOS_PIN_SD1_D3,
    .bits = {0x4000u, 0x8000u},
    .width = 4,
    .set = {{{0x0u, 0x1u}}, {{0x0u, 0x4001u}}},
    .clear = {{{0x0u, 0x4001u}}, {{0x0u, 0x1u}}},
    .toggle = {{{0x0u, 0x4001u}}, {{0x0u, 0x8001u}}},
    .write = {{{0x0u, 0x4001u}}, {{0x0u, 0x8001u}}},
    .output = {{{0x4u, 0x1u}}, {{0x4u, 0xC001u}}},
    .input = {{{0x4u, 0xC001u}}, {{0x4u, 0x1u}}},
    .levels = {{0x50u, 0x4001u}},
    .read = 0x4000u,
    .input_word = 0x3000u,
    .output_word = 0x3000u,
    .output_low_word = 0x3000u,
    .release_word = 0x3000u,
    .pulled_up = 0x3014u,
    .pulled_output = 0x3014u,
    .drained = WORD_NONE,
    .offer = {0x7, KOS_GPIO_CAN_OUTPUT},
    .drain = 0u,
    .regs = {.out = 0x00u, .direction = 0x04u},
    .input_only = NO_PIN,
};

#endif
