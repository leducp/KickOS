// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Where the ESP32-C6 keeps what a kos_pinmux_set word sets (arch/common/esp_pinmux.h).

#ifndef KICKOS_ARCH_RISCV_CHIP_ESP32C6_PINMUX_H
#define KICKOS_ARCH_RISCV_CHIP_ESP32C6_PINMUX_H

#include <kickos/chip_limits.h>

#include <stdint.h>

#include "esp_pinmux.h"
#include "regs/gpio.h"
#include "regs/io_mux.h"

namespace kickos::esp32c6::pinmux
{
    struct Chip
    {
        static constexpr uint32_t IO_MUX_MASK = 0xFF80u;
        static constexpr uint32_t IN_MASK = 0x7Fu;
        static constexpr uint32_t OUT_ARM = 1u << 23;
        static constexpr bool OUT_ARM_REQUIRED = true;
        static constexpr uint32_t OUT_SIMPLE = reg::gpio::OUT_SEL_SIMPLE;
        static constexpr uint32_t MCU_SEL_GPIO = reg::io_mux::MCU_SEL_GPIO_FUNC;
        static constexpr uint8_t IN_SIGNALS[] = {KICKOS_PIN_INPUT_SIGNALS};
        static constexpr esppinmux::direct_input DIRECT_INPUTS[] = {KICKOS_PIN_DIRECT_INPUTS};

        static constexpr uintptr_t in_sel(uint32_t signal) { return reg::gpio::func_in_sel_cfg(signal); }
        static constexpr uintptr_t out_sel(uint32_t pin) { return reg::gpio::func_out_sel_cfg(pin); }
        static constexpr uintptr_t pin_reg(uint32_t pin) { return reg::gpio::pin_reg(pin); }
        static constexpr uintptr_t enable_w1tc(uint32_t) { return reg::gpio::ENABLE_W1TC; }
        static constexpr uintptr_t io_mux(uint32_t pin) { return reg::io_mux::gpio(pin); }
        static constexpr bool drives(uint32_t) { return true; }
        // The IO MUX word reaches every pad whole.
        template <esppinmux::Reg r>
        static void rtc_pad(uint32_t, uint32_t)
        {
        }
    };
}

#endif
