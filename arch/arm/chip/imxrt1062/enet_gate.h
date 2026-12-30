// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The clocks of the ENET, the reset of the PHY it gives the 50 MHz of the RMII to, and the address in the chip's fuses, over
// the register accessor the chip passes. IMXRT1060RM Rev. 3.
//
// THE BOOT holds the PHY in reset and gives it its clock, and the first open lets it go. A PHY that gets its clock after its
// power has to be reset for 25 us with the clock there (DP83825I, SNLS638A, 6.6, T1 and note 1): the rest of the boot is
// longer. Every later open finds the pin high, so the link of a driver that died stays up.

#ifndef KICKOS_ARCH_ARM_CHIP_IMXRT1062_ENET_GATE_H
#define KICKOS_ARCH_ARM_CHIP_IMXRT1062_ENET_GATE_H

#include <kickos/arch/bounded_wait.h>
#include <kickos/sys/errno.h>

#include <stdint.h>

#include "regs/ccm.h"
#include "regs/gpio.h"
#include "regs/iomuxc.h"

namespace kickos::imxrt1062::enet_gate
{
    // A template argument, as in pinmux.h.
    using Reg = volatile uint32_t& (*)(uintptr_t address);

    // CCM_ANALOG_PLL_ENET, with its SET and CLR aliases (14.8.14).
    constexpr uintptr_t PLL = mmap::CCM_ANALOG_BASE + 0xE0u;
    constexpr uintptr_t PLL_SET = PLL + 0x4u;
    constexpr uintptr_t PLL_CLR = PLL + 0x8u;
    constexpr uint32_t PLL_LOCK = 1u << 31;
    constexpr uint32_t PLL_25M_EN = 1u << 21; // ref_enetpll2, the clock of the time stamps (Table 14-4)
    constexpr uint32_t PLL_BYPASS = 1u << 16;
    constexpr uint32_t PLL_ENABLE = 1u << 13;
    constexpr uint32_t PLL_POWERDOWN = 1u << 12;
    constexpr uint32_t PLL_DIV = 0x3u;
    constexpr uint32_t PLL_DIV_50M = 0x1u;

    // ENET_REF_CLK on GPIO_B1_10, GPIO2_IO26 (Table 10-1).
    constexpr uint32_t CLOCK_BIT = 26u;

    // MAC1_ADDR[47:0], its low word first (23.6.1.21, 23.6.1.22), and PALR and PAUR (41.5.1.12, 41.5.1.13).
    constexpr uintptr_t FUSE_MAC0 = mmap::OCOTP_BASE + 0x620u;
    constexpr uintptr_t FUSE_MAC1 = mmap::OCOTP_BASE + 0x630u;
    constexpr uintptr_t PALR = mmap::ENET_BASE + 0xE4u;
    constexpr uintptr_t PAUR = mmap::ENET_BASE + 0xE8u;

    // Gives the ENET the address in the fuses, which an open that names none then finds there. Blank fuses leave it none.
    template <Reg r>
    void address_give()
    {
        r(reg::ccm::CCGR2) = r(reg::ccm::CCGR2) | reg::ccm::CCGR2_OCOTP;
        uint32_t const low = r(FUSE_MAC0);
        uint32_t const high = r(FUSE_MAC1) & 0xFFFFu; // the other half is the second ENET's
        r(PALR) = high << 16 | low >> 16;
        r(PAUR) = low << 16;
    }

    // `reset_bit` is the pin of GPIO2 that resets the PHY, low. The PLL locks within 11250 cycles of 24 MHz, 469 us
    // (IMXRT1060CEC Rev. 4, Table 17).
    template <Reg r>
    void boot(uint32_t reset_bit)
    {
        uint32_t const pin = 1u << reset_bit;
        r(reg::ccm::CCGR0) = r(reg::ccm::CCGR0) | reg::ccm::CCGR0_GPIO2;
        r(reg::iomuxc::GPR27) = r(reg::iomuxc::GPR27) & ~pin;
        r(reg::gpio::GPIO2_DR_CLEAR) = pin;
        r(reg::gpio::GPIO2_GDIR) = r(reg::gpio::GPIO2_GDIR) | pin;
        r(reg::iomuxc::sw_pad(2u, reset_bit)) = reg::iomuxc::PAD_CTL_RESET;
        r(reg::iomuxc::sw_mux(2u, reset_bit)) = reg::iomuxc::MUX_ALT5;

        r(PLL_SET) = PLL_BYPASS;
        r(PLL_CLR) = PLL_DIV & ~PLL_DIV_50M;
        r(PLL_SET) = PLL_DIV_50M | PLL_ENABLE | PLL_25M_EN;
        r(PLL_CLR) = PLL_POWERDOWN;
        if (not kickos::arch::wait_set(r(PLL), PLL_LOCK))
        {
            return; // enable() refuses the port
        }
        r(PLL_CLR) = PLL_BYPASS;
        // Whether the clock out of the pad goes through the block's gate is written nowhere.
        r(reg::ccm::CCGR1) = r(reg::ccm::CCGR1) | reg::ccm::CCGR1_ENET;
        address_give<r>();
        // ENET1_CLK_SEL stays 0: the RMII runs from the PLL, and the pad of ENET_REF_CLK gives it out (11.3.2).
        r(reg::iomuxc::GPR1) = (r(reg::iomuxc::GPR1) & ~reg::iomuxc::GPR1_ENET1_CLK_SEL)
                               | reg::iomuxc::GPR1_ENET1_TX_CLK_DIR;
        r(reg::iomuxc::ENET_IPG_CLK_RMII_SELECT_INPUT) = 1u;
        r(reg::iomuxc::sw_pad(2u, CLOCK_BIT)) = reg::iomuxc::PAD_CTL_CLOCK_50M;
        r(reg::iomuxc::sw_mux(2u, CLOCK_BIT)) = reg::iomuxc::MUX_ALT6 | reg::iomuxc::SION_BIT;
    }

    // -KOS_EIO for a PLL that does not run.
    template <Reg r>
    int enable(uint32_t reset_bit)
    {
        r(reg::ccm::CCGR1) = r(reg::ccm::CCGR1) | reg::ccm::CCGR1_ENET;
        uint32_t const pll = r(PLL);
        if ((pll & PLL_POWERDOWN) != 0u)
        {
            return 0; // boot() found no DMA memory for the port, which its open refuses
        }
        if ((pll & PLL_LOCK) == 0u)
        {
            return -KOS_EIO;
        }
        r(reg::gpio::GPIO2_DR_SET) = 1u << reset_bit;
        return 0;
    }

    // ipg_clk_root (Table 14-4), which CBCDR.IPG_PODF divides from the core's (14.7.5).
    template <Reg r>
    uint32_t clock_hz(uint32_t core_hz)
    {
        return core_hz / (((r(reg::ccm::CBCDR) >> reg::ccm::CBCDR_IPG_PODF_SHIFT) & 0x3u) + 1u);
    }
}

#endif
