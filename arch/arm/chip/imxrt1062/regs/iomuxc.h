// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// NXP i.MX RT1062 IOMUXC pin-mux register map (RM ch.11): the SW_MUX_CTL_PAD_* mux
// selects, the SW_PAD_CTL_PAD_* pad controls, and the *_SELECT_INPUT daisy-chain registers
// that pick which pad drives a peripheral input (RM 11.3).

#ifndef KICKOS_ARCH_ARM_CHIP_IMXRT1062_REGS_IOMUXC_H
#define KICKOS_ARCH_ARM_CHIP_IMXRT1062_REGS_IOMUXC_H

#include <kickos/chip_mmap.h>

#include <stdint.h>

namespace kickos::imxrt1062::reg::iomuxc
{
    // The pad GPIO port `bank`'s pin `bit` leaves by, counted from GPIO_EMC_00: 42 EMC pads, then
    // the 32 of AD_B0 and AD_B1, the 32 of B0 and B1, the 6 of SD_B0 and the 12 of SD_B1. Port 3
    // takes SD_B1, SD_B0 and the last 10 of EMC, in that order (Table 10-1, pp.300-303).
    constexpr uint32_t pad_index(uint32_t bank, uint32_t bit)
    {
        switch (bank)
        {
            case 1u:
            {
                return 42u + bit;
            }
            case 2u:
            {
                return 74u + bit;
            }
            case 3u:
            {
                if (bit < 12u)
                {
                    return 112u + bit;
                }
                if (bit < 18u)
                {
                    return 106u + (bit - 12u);
                }
                return 32u + (bit - 18u);
            }
            default:
            {
                return bit;
            }
        }
    }

    // SW_MUX_CTL_PAD and SW_PAD_CTL_PAD, one word per pad from GPIO_EMC_00 at 0x014 and 0x204 (RM
    // 11.6.1, 11.6.125).
    constexpr uintptr_t sw_mux(uint32_t bank, uint32_t bit)
    {
        return mmap::IOMUXC_BASE + 0x014u + pad_index(bank, bit) * 4u;
    }
    constexpr uintptr_t sw_pad(uint32_t bank, uint32_t bit)
    {
        return mmap::IOMUXC_BASE + 0x204u + pad_index(bank, bit) * 4u;
    }
    // GPIO_AD_B0_00, GPIO_B0_00, GPIO_SD_B0_00, GPIO_SD_B1_00 and GPIO_EMC_41 (RM 11.6.43, 11.6.75,
    // 11.6.107, 11.6.113, 11.6.42).
    static_assert(sw_mux(1u, 0u) == mmap::IOMUXC_BASE + 0x0BCu and sw_mux(2u, 0u) == mmap::IOMUXC_BASE + 0x13Cu
                      and sw_mux(3u, 12u) == mmap::IOMUXC_BASE + 0x1BCu
                      and sw_mux(3u, 0u) == mmap::IOMUXC_BASE + 0x1D4u
                      and sw_mux(3u, 27u) == mmap::IOMUXC_BASE + 0x0B8u,
                  "a port's pin reaches another pin's pad");

    // What most pads reset to: push-pull, drive R0/6, 150 MHz, the keeper (IMXRT1060RM Rev. 3,
    // 11.6.170). GPIO_EMC_27 and GPIO_AD_B0_04 to 11, the debug and boot pins among them, reset to
    // another value (11.6.152, 11.6.171 to 11.6.178).
    constexpr uint32_t PAD_CTL_RESET = 0x10B0u;
    // Keeper, R0/6, 200 MHz and the fast slew, as teensy41.yaml has the pad for the open.
    constexpr uint32_t PAD_CTL_CLOCK_50M = 0x10F1u;

    // Daisy-chain input selects: which pad feeds an LPUART's RX (RM 11.6.327 to 11.6.340,
    // pp.848-858). LPUART1's RX has one pad and no select.
    constexpr uintptr_t LPUART2_RX_SELECT_INPUT = mmap::IOMUXC_BASE + 0x52Cu;
    constexpr uintptr_t LPUART3_RX_SELECT_INPUT = mmap::IOMUXC_BASE + 0x538u;
    constexpr uintptr_t LPUART4_RX_SELECT_INPUT = mmap::IOMUXC_BASE + 0x540u;
    constexpr uintptr_t LPUART5_RX_SELECT_INPUT = mmap::IOMUXC_BASE + 0x548u;
    constexpr uintptr_t LPUART6_RX_SELECT_INPUT = mmap::IOMUXC_BASE + 0x550u;
    constexpr uintptr_t LPUART7_RX_SELECT_INPUT = mmap::IOMUXC_BASE + 0x558u;
    constexpr uintptr_t LPUART8_RX_SELECT_INPUT = mmap::IOMUXC_BASE + 0x560u;

    // The other inputs with several pads (RM 11.6.263 to 11.6.268, pp.791-795).
    constexpr uintptr_t ENET_IPG_CLK_RMII_SELECT_INPUT = mmap::IOMUXC_BASE + 0x42Cu;
    constexpr uintptr_t ENET_MDIO_SELECT_INPUT = mmap::IOMUXC_BASE + 0x430u;
    constexpr uintptr_t ENET0_RXDATA_SELECT_INPUT = mmap::IOMUXC_BASE + 0x434u;
    constexpr uintptr_t ENET1_RXDATA_SELECT_INPUT = mmap::IOMUXC_BASE + 0x438u;
    constexpr uintptr_t ENET_RXEN_SELECT_INPUT = mmap::IOMUXC_BASE + 0x43Cu;
    constexpr uintptr_t ENET_RXERR_SELECT_INPUT = mmap::IOMUXC_BASE + 0x440u;

    // GPR1 (RM 11.3.2): the ENET's RMII clock goes out of its pad, or comes in by it.
    constexpr uintptr_t GPR1 = mmap::IOMUXC_GPR_BASE + 0x04u;
    constexpr uint32_t GPR1_ENET1_CLK_SEL = 1u << 13;
    constexpr uint32_t GPR1_ENET1_TX_CLK_DIR = 1u << 17;

    // GPR27 (RM 11.3.28), in the SEPARATE IOMUXC_GPR block. Bit n picks which instance owns
    // pad n of the shared GPIO2/GPIO7 pair: 0 = GPIO2, 1 = GPIO7. Resets to 0.
    constexpr uintptr_t GPR27 = mmap::IOMUXC_GPR_BASE + 0x6Cu;

    // The GPR of the pair of GPIO `port`, 1 to 4: GPR26 to GPR29 (RM 11.3.27 to 11.3.30).
    constexpr uintptr_t port_gpr(uint32_t port) { return mmap::IOMUXC_GPR_BASE + 0x68u + 4u * (port - 1u); }
    static_assert(port_gpr(2u) == GPR27, "GPIO2's GPR is another one");

    // SW_MUX_CTL_PAD field encoding.
    constexpr uint32_t SION_BIT = 1u << 4;     // software-input-on
    constexpr uint32_t MUX_FIELD_MASK = 0x1Fu; // MUX_MODE | SION, the bits arch_pinmux_set writes

    constexpr uint32_t MUX_ALT5 = 5u; // ALT5 = GPIO, on every pad of this block
    constexpr uint32_t MUX_ALT6 = 6u;
}

#endif
