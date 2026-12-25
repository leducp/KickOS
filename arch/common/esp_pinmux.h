// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What KOS_SYS_PINMUX_SET writes of a pin on the ESP32 and the ESP32-C6, over the register accessor
// the chip passes, so a host unit test can pin it. The two parts share the shape of the IO MUX and
// the GPIO matrix, and `Chip` states where each keeps them (TRM ESP32 v5.8 chapter 6, ESP32-C6 v1.2
// chapter 7).
//
// word encoding, the same on both but for the bit that arms the output signal:
//   [0]                  open drain (GPIO_PINn PAD_DRIVER)
//   [1]                  route the pad's level to the input signal in Chip::IN_MASK
//   [15:7]               the IO MUX word: pulls, FUN_IE, FUN_DRV, MCU_SEL, and FILTER_EN on the C6
//   Chip::IN_MASK, [16]  that input signal, 0 without bit 1
//   Chip::OUT_ARM        the pad drives the output signal in [31:24]
//   [31:24]              that output signal, 0 without the arm
// The word leaves the pin's GPIO output, GPIO_ENABLE and GPIO_OUT, as it finds it, but for a pad that
// only feeds an input: that one stops driving.
// The IO MUX's sleep settings, its [6:0], are refused: nothing here puts a pad in its sleep mode.

#ifndef KICKOS_ARCH_COMMON_ESP_PINMUX_H
#define KICKOS_ARCH_COMMON_ESP_PINMUX_H

#include <kickos/sys/errno.h>

#include <stddef.h>
#include <stdint.h>

namespace kickos::esppinmux
{
    // The accessor is a template argument, so every register access is a direct call at most: this
    // runs under a system call, whose stack the build bounds.
    using Reg = volatile uint32_t& (*)(uintptr_t address);

    constexpr uint32_t OPEN_DRAIN = 1u << 0;
    constexpr uint32_t IN_ROUTE = 1u << 1;
    constexpr uint32_t MCU_SEL_S = 12u;
    constexpr uint32_t MCU_SEL_MASK = 0x7u;
    constexpr uint32_t IN_S = 16u;
    constexpr uint32_t OUT_S = 24u;
    constexpr uint32_t OUT_MASK = 0xFFu;

    // GPIO_FUNCn_IN_SEL_CFG: [5:0] the pad, SIG_IN_SEL routing the signal through the matrix. HIGH
    // in the pad's place reads as a level that never falls, an idle line to a UART.
    constexpr uint32_t IN_SEL_PAD_MASK = 0x3Fu;
    constexpr uint32_t IN_SEL_HIGH = 0x38u;
    constexpr uint32_t SIG_IN_SEL = 1u << 7;
    constexpr uint32_t PAD_DRIVER = 1u << 2; // of GPIO_PINn

    // A pin whose IO MUX function `selector` takes its level to input signal `signal` past the matrix.
    struct direct_input
    {
        uint16_t pin;
        uint8_t selector;
        uint8_t signal;
    };

    // The IO MUX word's pull-down, pull-up and drive.
    constexpr uint32_t FUN_WPD = 1u << 7;
    constexpr uint32_t FUN_WPU = 1u << 8;
    constexpr uint32_t FUN_DRV_S = 10u;
    constexpr uint32_t FUN_DRV_MASK = 0x3u;

    constexpr uint32_t mcu_sel(uint32_t word)
    {
        return (word >> MCU_SEL_S) & MCU_SEL_MASK;
    }

    template <typename Chip>
    constexpr int refusal(uint32_t pin, uint32_t word)
    {
        constexpr uint32_t FIELDS = OPEN_DRAIN | IN_ROUTE | Chip::IO_MUX_MASK | (Chip::IN_MASK << IN_S)
                                    | Chip::OUT_ARM | (OUT_MASK << OUT_S);
        bool const on_matrix = mcu_sel(word) == Chip::MCU_SEL_GPIO;
        bool const names_out = (word & Chip::OUT_ARM) != 0u;
        if ((word & ~FIELDS) != 0u or ((word & IN_ROUTE) == 0u and ((word >> IN_S) & Chip::IN_MASK) != 0u)
            or (not names_out and (word >> OUT_S) != 0u) or (names_out and not on_matrix))
        {
            return -KOS_EINVAL;
        }
        if (names_out and not Chip::drives(pin))
        {
            return -KOS_EINVAL;
        }
        // A pad left on the matrix without its signal would take the one an earlier holder named.
        if (Chip::OUT_ARM_REQUIRED and on_matrix and not names_out)
        {
            return -KOS_EINVAL;
        }
        return 0;
    }

    template <typename Chip, Reg r>
    void write(uint32_t pin, uint32_t word)
    {
        uint32_t const in_signal = (word >> IN_S) & Chip::IN_MASK;
        uint32_t out_signal = Chip::OUT_SIMPLE;
        if ((word & Chip::OUT_ARM) != 0u)
        {
            out_signal = word >> OUT_S;
        }

        // Whoever heard this pad through the matrix under its last word stops here: the pad may be
        // another task's now. An input a function of the pad reached past the matrix is not parked:
        // it reads what the part gives an input no pad selects.
        for (uint8_t const signal : Chip::IN_SIGNALS)
        {
            uint32_t const heard = r(Chip::in_sel(signal));
            if ((heard & (SIG_IN_SEL | IN_SEL_PAD_MASK)) == (SIG_IN_SEL | pin))
            {
                r(Chip::in_sel(signal)) = SIG_IN_SEL | IN_SEL_HIGH;
            }
        }
        // The drain comes ahead of the output signal, which then never drives a shared line high.
        uint32_t pad = r(Chip::pin_reg(pin)) & ~PAD_DRIVER;
        if ((word & OPEN_DRAIN) != 0u)
        {
            pad |= PAD_DRIVER;
        }
        r(Chip::pin_reg(pin)) = pad;
        if (mcu_sel(word) == Chip::MCU_SEL_GPIO)
        {
            // An input alone: the pad must not go on driving what a GPIO window last enabled.
            if ((word & IN_ROUTE) != 0u and out_signal == Chip::OUT_SIMPLE)
            {
                r(Chip::enable_w1tc(pin)) = 1u << (pin % 32u);
            }
            if (Chip::drives(pin))
            {
                r(Chip::out_sel(pin)) = out_signal;
            }
        }
        // The pad comes after its signal, so it never drives the one an earlier word selected, and
        // ahead of the input, so the signal never sees a pad whose buffer is off.
        r(Chip::io_mux(pin)) = word & Chip::IO_MUX_MASK;
        Chip::template rtc_pad<r>(pin, word);
        for (direct_input const& d : Chip::DIRECT_INPUTS)
        {
            if (d.pin == pin and d.selector == mcu_sel(word))
            {
                r(Chip::in_sel(d.signal)) = 0u;
            }
        }
        if ((word & IN_ROUTE) != 0u)
        {
            r(Chip::in_sel(in_signal)) = SIG_IN_SEL | pin;
        }
    }
}

#endif
