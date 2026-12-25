// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The values the RP2xxx bring-up computes, free of the chips' register headers so a host unit
// test can pin them: the alias offsets, the system timer's tick divisor, the pad side of a pin
// function and the RESETS bit a granted UART is released by.

#ifndef KICKOS_ARCH_ARM_CHIP_RP2XXX_BRINGUP_VALUES_H
#define KICKOS_ARCH_ARM_CHIP_RP2XXX_BRINGUP_VALUES_H

#include <stdint.h>

namespace kickos::rp2xxx
{
    // Every APB register is mirrored at these offsets from its own address; SIO is not.
    constexpr uintptr_t ATOMIC_SET = 0x2000u;
    constexpr uintptr_t ATOMIC_CLR = 0x3000u;

    // arch_clock_now reads the system timer as microseconds.
    constexpr uint32_t TICK_HZ = 1000000u;
    // CYCLES is 9 bits on both parts (RP2040 WATCHDOG TICK, RP2350 DS 8.5.1).
    constexpr uint32_t TICK_CYCLES_MAX = 0x1ffu;

    // The tick generator's divisor of clk_ref at `ref_hz`, rounded to the nearest.
    constexpr uint32_t tick_cycles(uint32_t ref_hz)
    {
        uint32_t cycles = (ref_hz + (TICK_HZ / 2u)) / TICK_HZ;
        if (cycles == 0u)
        {
            cycles = 1u;
        }
        if (cycles > TICK_CYCLES_MAX)
        {
            cycles = TICK_CYCLES_MAX;
        }
        return cycles;
    }

    // KOS_SYS_PINMUX_SET's func word: [4:0] the IO_BANK0 funcsel, PIN_INPUT sets the pad's input
    // enable, PIN_DRIVE clears its output disable, PIN_SIO_OUT enables the SIO output and its
    // absence disables it. PIN_SIO_LOW and PIN_SIO_HIGH give that output its level, which it keeps
    // without either. PIN_PAD says [15:10] are the pad register's [5:0]: DRIVE, PUE, PDE,
    // SCHMITT and SLEWFAST; without it they take their reset value. A word without PIN_INPUT or
    // PIN_DRIVE leaves that enable as it finds it.
    constexpr uint32_t PIN_FUNCSEL_MASK = 0x1fu;
    constexpr uint32_t PIN_INPUT = 1u << 8;
    constexpr uint32_t PIN_DRIVE = 1u << 9;
    constexpr uint32_t PIN_SIO_OUT = 1u << 16;
    constexpr uint32_t PIN_PAD = 1u << 17;
    constexpr uint32_t PIN_SIO_LOW = 1u << 18;
    constexpr uint32_t PIN_SIO_HIGH = 1u << 19;
    constexpr uint32_t PIN_PAD_SHIFT = 10u;
    constexpr uint32_t PAD_SETTINGS = 0x3Fu;
    // 4 mA, the pull-down, the Schmitt trigger, the slow edge: every bank 0 pad's (RP2040 datasheet
    // RP-008371-DS-1, 2.19.6.3; RP2350 datasheet RP-008373-DS-2, 9.11.3).
    constexpr uint32_t PAD_SETTINGS_RESET = 0x16u;
    constexpr uint32_t PIN_FIELDS =
        PIN_FUNCSEL_MASK | PIN_INPUT | PIN_DRIVE | PIN_SIO_OUT | PIN_PAD | (PAD_SETTINGS << PIN_PAD_SHIFT)
        | PIN_SIO_LOW | PIN_SIO_HIGH;
    static_assert(((PIN_INPUT | PIN_DRIVE | PIN_SIO_OUT) & PIN_FUNCSEL_MASK) == 0u
                      and (PIN_INPUT & PIN_DRIVE) == 0u
                      and ((PIN_INPUT | PIN_DRIVE) & PIN_SIO_OUT) == 0u,
                  "each flag of the func word is a bit of its own, outside the funcsel");
    static_assert(PIN_FUNCSEL_MASK == 0x0000001fu and PIN_INPUT == 0x00000100u
                      and PIN_DRIVE == 0x00000200u and PIN_SIO_OUT == 0x00010000u,
                  "a moved bit changes KOS_SYS_PINMUX_SET's func word for every caller");

    // Whether `func` is a word KOS_SYS_PINMUX_SET takes.
    constexpr bool pin_word_ok(uint32_t func)
    {
        bool const states_pad = (func & PIN_PAD) != 0u;
        uint32_t const level = func & (PIN_SIO_LOW | PIN_SIO_HIGH);
        if ((level != 0u and (func & PIN_SIO_OUT) == 0u) or level == (PIN_SIO_LOW | PIN_SIO_HIGH))
        {
            return false;
        }
        return (func & ~PIN_FIELDS) == 0u
               and (states_pad or (func & (PAD_SETTINGS << PIN_PAD_SHIFT)) == 0u);
    }

    // The pad register's [5:0] under `func`.
    constexpr uint32_t pad_settings(uint32_t func)
    {
        if ((func & PIN_PAD) == 0u)
        {
            return PAD_SETTINGS_RESET;
        }
        return (func >> PIN_PAD_SHIFT) & PAD_SETTINGS;
    }

    // The pad bits `func` clears in one store: the part's `release` bits always, its output
    // disable `od` on PIN_DRIVE.
    constexpr uint32_t pad_clear(uint32_t func, uint32_t release, uint32_t od)
    {
        uint32_t clr = release;
        if ((func & PIN_DRIVE) != 0u)
        {
            clr |= od;
        }
        return clr;
    }

    struct UartResets
    {
        uintptr_t uart0_base;
        uintptr_t uart1_base;
        uint32_t uart0_reset;
        uint32_t uart1_reset;
    };

    // The RESETS bit arch_periph_enable releases for `base`, or 0 for a base it refuses: the
    // console UART and every base that is not a UART's.
    constexpr uint32_t grant_reset(UartResets const& part, uintptr_t console, uintptr_t base)
    {
        if (base == console)
        {
            return 0u;
        }
        if (base == part.uart0_base)
        {
            return part.uart0_reset;
        }
        if (base == part.uart1_base)
        {
            return part.uart1_reset;
        }
        return 0u;
    }
}

#endif
