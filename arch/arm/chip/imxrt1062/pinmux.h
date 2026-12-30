// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What KOS_SYS_PINMUX_SET writes of a pad, its mux and its daisy once the pad itself is admitted, over
// the register accessor the chip passes, so a host unit test can pin it.

#ifndef KICKOS_ARCH_ARM_CHIP_IMXRT1062_PINMUX_H
#define KICKOS_ARCH_ARM_CHIP_IMXRT1062_PINMUX_H

#include <kickos/sys/errno.h>

#include <stdint.h>

#include "regs/iomuxc.h"

namespace kickos::imxrt1062::pinmux
{
    // The accessor is a template argument, so every register access is a direct call at most: this
    // runs under a system call, whose stack the build bounds.
    using Reg = volatile uint32_t& (*)(uintptr_t address);

    // A SELECT_INPUT value hands the input to one (pad, MUX_MODE) pair: a row admits that alone.
    struct daisy_row
    {
        uintptr_t select_input;
        uint32_t port;
        uint32_t pin;
        uint32_t mux_mode;
        uint32_t value;
    };

    // A pin's pair not listed here has no input select this call writes.
    constexpr daisy_row DAISY[] = {
        {reg::iomuxc::LPUART6_RX_SELECT_INPUT, 1u, 3u, 2u, 1u}, // GPIO_AD_B0_03 ALT2, RM 11.6.336
        {reg::iomuxc::ENET0_RXDATA_SELECT_INPUT, 2u, 20u, 3u, 1u}, // GPIO_B1_04 ALT3, RM 11.6.265
        {reg::iomuxc::ENET1_RXDATA_SELECT_INPUT, 2u, 21u, 3u, 1u}, // GPIO_B1_05 ALT3, RM 11.6.266
        {reg::iomuxc::ENET_RXEN_SELECT_INPUT, 2u, 22u, 3u, 1u}, // GPIO_B1_06 ALT3, RM 11.6.267
        {reg::iomuxc::ENET_IPG_CLK_RMII_SELECT_INPUT, 2u, 26u, 6u, 1u}, // GPIO_B1_10 ALT6, RM 11.6.263
        {reg::iomuxc::ENET_RXERR_SELECT_INPUT, 2u, 27u, 3u, 1u}, // GPIO_B1_11 ALT3, RM 11.6.268
        {reg::iomuxc::ENET_MDIO_SELECT_INPUT, 2u, 31u, 0u, 2u}, // GPIO_B1_15 ALT0, RM 11.6.264
    };

    // func encoding:
    //   bits[4:0]   MUX_MODE | SION, written to SW_MUX_CTL_PAD
    //   bit[5]      the word carries SW_PAD_CTL_PAD, in the fields below; without it the pad takes
    //               PAD_CTL_RESET, what most pads reset to
    //   bits[8:6]   DSE     bits[10:9]  SPEED   bit[11] SRE   bit[12] ODE
    //   bit[13]     PKE     bit[14]     PUE     bits[18:17] PUS   bit[19] HYS
    //   bit[16]     write the input select of the pad's own function
    //   bits[23:20] its value
    // and the rest 0.
    constexpr uint32_t PAD_WRITE = 1u << 5;
    constexpr uint32_t PAD_FIELDS = 0xE7FC0u;
    constexpr uint32_t HAS_DAISY = 1u << 16;
    constexpr uint32_t DAISY_SHIFT = 20u;
    constexpr uint32_t DAISY_VALUE = 0xFu;
    constexpr uint32_t FUNC_FIELDS = reg::iomuxc::MUX_FIELD_MASK | PAD_WRITE | PAD_FIELDS | HAS_DAISY
                                     | (DAISY_VALUE << DAISY_SHIFT);

    // SW_PAD_CTL_PAD under `func`: SRE [0], DSE [5:3], SPEED [7:6], ODE [11], PKE [12], PUE [13],
    // PUS [15:14], HYS [16] (IMXRT1060RM Rev. 3, 11.6.170).
    constexpr uint32_t pad_ctl(uint32_t func)
    {
        if ((func & PAD_WRITE) == 0u)
        {
            return reg::iomuxc::PAD_CTL_RESET;
        }
        return ((func >> 11) & 0x1u) | (((func >> 6) & 0x7u) << 3) | (((func >> 9) & 0x3u) << 6)
               | (((func >> 12) & 0x7u) << 11) | (((func >> 17) & 0x7u) << 14);
    }

    constexpr daisy_row const* daisy_of(uint32_t port, uint32_t pin, uint32_t mux_mode)
    {
        for (daisy_row const& row : DAISY)
        {
            if (row.port == port and row.pin == pin and row.mux_mode == mux_mode)
            {
                return &row;
            }
        }
        return nullptr;
    }

    // A refused call writes nothing.
    template <Reg r>
    int set(uint32_t port, uint32_t pin, uint32_t func)
    {
        uint32_t const field = func & reg::iomuxc::MUX_FIELD_MASK;
        uint32_t const daisy_value = (func >> DAISY_SHIFT) & DAISY_VALUE;
        bool const has_daisy = (func & HAS_DAISY) != 0u;
        daisy_row const* const row = daisy_of(port, pin, field & ~reg::iomuxc::SION_BIT);
        if ((func & ~FUNC_FIELDS) != 0u or ((func & PAD_WRITE) == 0u and (func & PAD_FIELDS) != 0u)
            or (has_daisy and (row == nullptr or row->value != daisy_value))
            or (not has_daisy and daisy_value != 0u))
        {
            return -KOS_EINVAL;
        }
        // The pad first, so an open-drain line is never driven high.
        r(reg::iomuxc::sw_pad(port, pin)) = pad_ctl(func);
        r(reg::iomuxc::sw_mux(port, pin)) = field;
        if (has_daisy)
        {
            r(row->select_input) = daisy_value;
        }
        return 0;
    }
}

#endif
