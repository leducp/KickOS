// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The stm32f411 windows, from RM0383 Table 1.

#ifndef KICKOS_TESTS_UNIT_GRANTAPERTURE_CASES_STM32F411_H
#define KICKOS_TESTS_UNIT_GRANTAPERTURE_CASES_STM32F411_H

#include "../aperture_case.h"

#define CASE_BITBAND 1

// A port's levels through the bit-band alias, 32 bytes of it to a register byte (2.3.3): GPIOx_IDR and
// GPIOx_ODR, and no other register of the port.
#define F411_PORT_CASES(NAME, ALIAS)                                             \
    {NAME " levels", (ALIAS) + 0x200u, 0x100u, 0},                               \
    {NAME " PUPDR alias", (ALIAS) + 0x100u, 0x100u, -KOS_EINVAL},                \
    {NAME " BSRR alias", (ALIAS) + 0x300u, 0x100u, -KOS_EINVAL},                 \
    {NAME " whole port alias", (ALIAS), 0x400u, -KOS_EINVAL},                    \
    {NAME " half its levels", (ALIAS) + 0x280u, 0x80u, -KOS_EPERM},              \
    {NAME " eight outputs", (ALIAS) + 0x2A0u, 0x20u, -KOS_EPERM}

constexpr ApertureCase CASES[] = {
    {"WWDG", 0x40002C00u, 0x400u, 0},
    {"IWDG", 0x40003000u, 0x400u, 0},
    {"PWR", 0x40007000u, 0x400u, -KOS_EINVAL},
    {"SYSCFG", 0x40013800u, 0x400u, -KOS_EINVAL},
    {"EXTI", 0x40013C00u, 0x400u, -KOS_EINVAL},
    {"GPIOA", 0x40020000u, 0x400u, -KOS_EINVAL},
    {"RCC", 0x40023800u, 0x400u, -KOS_EINVAL},
    {"FLASH", 0x40023C00u, 0x400u, -KOS_EINVAL},
    {"TIM2", 0x40000000u, 0x400u, -KOS_EPERM},
    {"USART2", 0x40004400u, 0x400u, 0},
    F411_PORT_CASES("GPIOA", 0x42400000u),
    F411_PORT_CASES("GPIOB", 0x42408000u),
    F411_PORT_CASES("GPIOC", 0x42410000u),
    F411_PORT_CASES("GPIOD", 0x42418000u),
    F411_PORT_CASES("GPIOE", 0x42420000u),
    F411_PORT_CASES("GPIOH", 0x42438000u),
    {"GPIOA levels, no alias", 0x40020000u, 0x20u, -KOS_EINVAL},
    {"USART2 alias", 0x42088000u, 0x100u, -KOS_EINVAL},
    {"RCC alias", 0x42470000u, 0x100u, -KOS_EINVAL},
    {"SRAM alias", 0x22000000u, 0x100u, -KOS_EINVAL},
    KICKOS_CASE_ARMV7M_MPU,
};

#endif
