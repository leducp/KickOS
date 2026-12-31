// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ESP32 GPIO + IO_MUX register map (ESP32 TRM GPIO / IO_MUX chapters), as
// used by the kernel diagnostic LED on GPIO2 (DOIT DevKit v1 / NodeMCU-32S blue
// LED, active-high).

#ifndef KICKOS_ARCH_XTENSA_CHIP_ESP32_REGS_GPIO_H
#define KICKOS_ARCH_XTENSA_CHIP_ESP32_REGS_GPIO_H

#include <kickos/chip_mmap.h>

#include <stdint.h>

namespace kickos::esp32::reg::gpio
{
    // Write-1-to-set / write-1-to-clear registers. Bit n of an OUT1 or ENABLE1 one is GPIO 32 + n.
    constexpr uintptr_t OUT_W1TS = mmap::GPIO_BASE + 0x08u;
    constexpr uintptr_t OUT_W1TC = mmap::GPIO_BASE + 0x0Cu;
    constexpr uintptr_t OUT1_W1TS = mmap::GPIO_BASE + 0x14u;
    constexpr uintptr_t OUT1_W1TC = mmap::GPIO_BASE + 0x18u;
    constexpr uintptr_t ENABLE_W1TS = mmap::GPIO_BASE + 0x24u;
    constexpr uintptr_t ENABLE_W1TC = mmap::GPIO_BASE + 0x28u;
    constexpr uintptr_t ENABLE1_W1TS = mmap::GPIO_BASE + 0x30u;
    constexpr uintptr_t ENABLE1_W1TC = mmap::GPIO_BASE + 0x34u;

    // Per-pin registers (TRM v5.8 Registers 6.30 and 6.32). A zero GPIO_PINn is a push-pull pad
    // with its interrupt off; an out-sel of OUT_SEL_SIMPLE drives the pad from GPIO_OUT and
    // GPIO_ENABLE.
    constexpr uintptr_t pin_reg(uint32_t pin) { return mmap::GPIO_BASE + 0x88u + 4u * pin; }
    constexpr uint32_t OUT_SEL_SIMPLE = 0x100u;

    // MCU_SEL=GPIO ([14:12]=2), DRV=2 ([11:10]=2), input disabled.
    constexpr uint32_t IO_MUX_GPIO_FUNC = (2u << 12) | (2u << 10);

    // IO_MUX word fields (for callers constructing `func`): MCU_SEL picks the pad
    // function (2 = GPIO matrix), FUN_IE enables the input buffer.
    constexpr uint32_t MCU_SEL_MASK = 0x7u << 12;
    constexpr uint32_t MCU_SEL_S = 12u;
    constexpr uint32_t MCU_SEL_GPIO = 2u; // the GPIO function, through the GPIO matrix
    constexpr uint32_t FUN_DRV_2 = 2u << 10;

    // GPIO matrix (Registers 6.31 and 6.32, pp.146-147). An input signal y takes the pad its
    // IN_SEL names once SIG_IN_SEL routes it through the matrix; a pad n drives the output
    // signal its OUT_SEL names, its output enable the peripheral's while OEN_SEL is 0.
    constexpr uintptr_t func_in_sel_cfg(uint32_t signal)
    {
        return mmap::GPIO_BASE + 0x130u + 0x4u * signal;
    }
    constexpr uintptr_t func_out_sel_cfg(uint32_t pin)
    {
        return mmap::GPIO_BASE + 0x530u + 0x4u * pin;
    }
    constexpr uint32_t SIG_IN_SEL = 1u << 7;
    constexpr uint32_t FUN_IE = 1u << 9;

    // GPIO-number -> IO_MUX register byte offset (from IO_MUX_BASE). The mapping is
    // SCRAMBLED in silicon (GPIO0 -> 0x44, GPIO2 -> 0x40, ...): it is NOT pin*4, so
    // it must be a literal table. 0 where the chip file states no pin. GPIO34..39 are
    // INPUT-ONLY pads.
    constexpr uint16_t IO_MUX_OFF[40] = {
        0x44, 0x88, 0x40, 0x84, 0x48, 0x6C, 0x60, 0x64, // GPIO0..7
        0x68, 0x5C, 0x58, 0x54, 0x34, 0x38, 0x30, 0x3C, // GPIO8..15
        0x4C, 0x50, 0x70, 0x74, 0x78, 0x7C, 0x80, 0x8C, // GPIO16..23
        0x00, 0x24, 0x28, 0x2C, 0x00, 0x00, 0x00, 0x00, // GPIO24..31 (24, 28..31 = none)
        0x1C, 0x20, 0x14, 0x18, 0x04, 0x08, 0x0C, 0x10, // GPIO32..39
    };
}

#endif
