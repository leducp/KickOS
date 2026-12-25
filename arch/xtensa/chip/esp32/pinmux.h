// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Where the ESP32 keeps what a kos_pinmux_set word sets (arch/common/esp_pinmux.h).

#ifndef KICKOS_ARCH_XTENSA_CHIP_ESP32_PINMUX_H
#define KICKOS_ARCH_XTENSA_CHIP_ESP32_PINMUX_H

#include <kickos/chip_limits.h>

#include <stdint.h>

#include "esp_pinmux.h"
#include "regs/gpio.h"

namespace kickos::esp32::pinmux
{
    // The RTC IO MUX registers, in the RTC block (TRM v5.8, 6.13.3).
    constexpr uintptr_t RTC_IO_BASE = mmap::RTC_CNTL_BASE + 0x400u;

    // A pad's register from the RTC IO MUX base, its RUE bit, RDE being the next, and its DRV field
    // (TRM v5.8, Registers 6.49 to 6.53; the GPIO of each RTC pad, Table 6.11-1).
    struct rtc_pad_row
    {
        uint8_t pin;
        uint8_t offset;
        uint8_t rue;
        uint8_t drv;
    };
    constexpr rtc_pad_row RTC_PADS[] = {
        {25, 0x84, 27, 30}, {26, 0x88, 27, 30}, {33, 0x8C, 27, 30}, {32, 0x8C, 22, 25}, {4, 0x94, 27, 29},
        {0, 0x98, 27, 29},  {2, 0x9C, 27, 29},  {15, 0xA0, 27, 29}, {13, 0xA4, 27, 29}, {12, 0xA8, 27, 29},
        {14, 0xAC, 27, 29}, {27, 0xB0, 27, 29},
    };

    struct Chip
    {
        static constexpr uint32_t IO_MUX_MASK = 0x7F80u;
        static constexpr uint32_t IN_MASK = 0xFFu;
        static constexpr uint32_t OUT_ARM = 1u << 15;
        // The GPIO function without the arm is the pin's own bit of GPIO_OUT.
        static constexpr bool OUT_ARM_REQUIRED = false;
        static constexpr uint32_t OUT_SIMPLE = reg::gpio::OUT_SEL_SIMPLE;
        static constexpr uint32_t MCU_SEL_GPIO = reg::gpio::MCU_SEL_GPIO;
        static constexpr uint8_t IN_SIGNALS[] = {KICKOS_PIN_INPUT_SIGNALS};
        static constexpr esppinmux::direct_input DIRECT_INPUTS[] = {KICKOS_PIN_DIRECT_INPUTS};

        static constexpr uintptr_t in_sel(uint32_t signal) { return reg::gpio::func_in_sel_cfg(signal); }
        static constexpr uintptr_t out_sel(uint32_t pin) { return reg::gpio::func_out_sel_cfg(pin); }
        static constexpr uintptr_t pin_reg(uint32_t pin) { return reg::gpio::pin_reg(pin); }
        static constexpr uintptr_t enable_w1tc(uint32_t pin)
        {
            if (pin >= 32u)
            {
                return reg::gpio::ENABLE1_W1TC;
            }
            return reg::gpio::ENABLE_W1TC;
        }
        static constexpr uintptr_t io_mux(uint32_t pin)
        {
            return mmap::IO_MUX_BASE + reg::gpio::IO_MUX_OFF[pin];
        }
        // GPIO34 to 39 are inputs alone, with no output select (Register 6.32).
        static constexpr bool drives(uint32_t pin) { return pin < 34u; }

        // The pads with an RTC function take their pulls and drive from their RTC IO MUX register:
        // on silicon the IO MUX word's pull-up does nothing there, whatever MUX_SEL is said to
        // choose (Register 6.53), and the touch pads' register resets with its pull-down on.
        template <esppinmux::Reg r>
        static void rtc_pad(uint32_t pin, uint32_t word)
        {
            for (rtc_pad_row const& row : RTC_PADS)
            {
                if (row.pin != pin)
                {
                    continue;
                }
                uintptr_t const reg = RTC_IO_BASE + row.offset;
                uint32_t const rue = 1u << row.rue;
                uint32_t const rde = 1u << (row.rue + 1u);
                uint32_t value = r(reg) & ~(rue | rde | (esppinmux::FUN_DRV_MASK << row.drv));
                if ((word & esppinmux::FUN_WPU) != 0u)
                {
                    value |= rue;
                }
                if ((word & esppinmux::FUN_WPD) != 0u)
                {
                    value |= rde;
                }
                value |= ((word >> esppinmux::FUN_DRV_S) & esppinmux::FUN_DRV_MASK) << row.drv;
                r(reg) = value;
                return;
            }
        }
    };
}

#endif
