// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What KOS_SYS_PINMUX_SET writes of a pad's mux and daisy once the pad itself is admitted, over
// the register accessor the chip passes, so a host unit test can pin it.

#ifndef KICKOS_ARCH_ARM_CHIP_IMXRT1062_PINMUX_H
#define KICKOS_ARCH_ARM_CHIP_IMXRT1062_PINMUX_H

#include <kickos/sys/errno.h>

#include <stddef.h>
#include <stdint.h>

#include "regs/iomuxc.h"

namespace kickos::imxrt1062::pinmux
{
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

    // Indexed by func bits[15:8]: the index is ABI, so a row is only ever appended.
    constexpr daisy_row DAISY[] = {
        {reg::iomuxc::LPUART6_RX_SELECT_INPUT, 1u, 3u, 2u, 1u}, // GPIO_AD_B0_03 ALT2, RM 11.6.336
    };
    constexpr size_t DAISY_COUNT = sizeof(DAISY) / sizeof(DAISY[0]);

    constexpr uint32_t HAS_DAISY = 1u << 16;
    constexpr uint32_t FUNC_FIELDS = reg::iomuxc::MUX_FIELD_MASK | 0xFF00u | HAS_DAISY | (0xFu << 20);

    constexpr uint32_t daisy_index(uint32_t func)
    {
        return (func >> 8) & 0xFFu;
    }

    constexpr uint32_t daisy_value(uint32_t func)
    {
        return (func >> 20) & 0xFu;
    }

    // func encoding:
    //   bits[4:0]   MUX_MODE | SION, written to SW_MUX_CTL_PAD
    //   bit[16]     has-daisy
    //   bits[15:8]  DAISY index
    //   bits[23:20] the value written to that row's SELECT_INPUT
    // and the rest 0.
    // A refused call writes nothing.
    inline int set(uint32_t port, uint32_t pin, uint32_t func, Reg r)
    {
        uint32_t const field = func & reg::iomuxc::MUX_FIELD_MASK;
        bool const has_daisy = (func & HAS_DAISY) != 0u;
        if ((func & ~FUNC_FIELDS) != 0u)
        {
            return -KOS_EINVAL;
        }
        if (has_daisy)
        {
            uint32_t const idx = daisy_index(func);
            if (idx >= DAISY_COUNT)
            {
                return -KOS_EINVAL;
            }
            daisy_row const& row = DAISY[idx];
            uint32_t const mode = field & ~reg::iomuxc::SION_BIT;
            if (row.port != port or row.pin != pin or row.mux_mode != mode
                or row.value != daisy_value(func))
            {
                return -KOS_EINVAL;
            }
        }
        r(reg::iomuxc::sw_mux(port, pin)) = field;
        if (has_daisy)
        {
            r(DAISY[daisy_index(func)].select_input) = daisy_value(func);
        }
        return 0;
    }
}

#endif
