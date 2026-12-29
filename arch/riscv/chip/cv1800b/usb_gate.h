// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The clocks and the resets of the USB core and its PHY, in the kernel's CLKGEN and RSTGEN: what the
// peripheral seams of arch.h do for the core's holder. CV1800B/CV1801B preliminary datasheet, 3.1.3.2
// (SOFT_RSTN_0, SOFT_RSTN_1) and 3.2.9 (clk_en_1).

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_USB_GATE_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_USB_GATE_H

#include <kickos/chip_mmap.h>
#include <kickos/io/mmio.h>

#include <stdint.h>

namespace kickos::cv1800b::usb_gate
{
    constexpr uintptr_t CLK_EN_1 = mmap::CLKGEN_BASE + 0x004;
    constexpr uint32_t EN_1_USB = (1u << 28) | (1u << 29); // clk_axi4_usb, clk_apb_usb
    constexpr uintptr_t SOFT_RSTN_0 = mmap::RSTGEN_BASE + 0x000;
    constexpr uint32_t RSTN_0_USB = 1u << 11; // 0: in reset
    constexpr uintptr_t SOFT_RSTN_1 = mmap::RSTGEN_BASE + 0x004;
    constexpr uint32_t RSTN_1_PHY = 1u << 26; // reg_soft_reset_x_combo_phy0

    // `at` is where the kernel reaches physical address 0. The PHY first: the core runs on its clock.
    // False for a block that stays in reset.
    inline bool enable(uintptr_t at)
    {
        r32(at + CLK_EN_1) = r32(at + CLK_EN_1) | EN_1_USB;
        r32(at + SOFT_RSTN_1) = r32(at + SOFT_RSTN_1) | RSTN_1_PHY;
        r32(at + SOFT_RSTN_0) = r32(at + SOFT_RSTN_0) | RSTN_0_USB;
        return (r32(at + SOFT_RSTN_1) & RSTN_1_PHY) != 0u and (r32(at + SOFT_RSTN_0) & RSTN_0_USB) != 0u;
    }

    // The core alone, which takes the device off the bus. The clocks and the PHY stay as they are.
    inline void reset(uintptr_t at)
    {
        r32(at + SOFT_RSTN_0) = r32(at + SOFT_RSTN_0) & ~RSTN_0_USB;
    }
}

#endif
