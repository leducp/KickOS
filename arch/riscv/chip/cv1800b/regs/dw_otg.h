// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Synopsys OTG core as the CV1800B seats it, device mode with the CPU moving the FIFOs. "DS" is the
// CV1800B/CV1801B preliminary datasheet, 12.6.3.3 (global registers) and 12.6.7.2 (device registers);
// "XMC" is the XMC4700/XMC4800 reference manual V1.3, 17.19 (registers), for the same core and for what the
// datasheet leaves out: the FIFOs, the endpoints and PCGCCTL.
//
// In neither, and read on the part: GRSTCTL_CSFT_RST_DONE and the FIFO limits.

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_REGS_DW_OTG_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_REGS_DW_OTG_H

#include <stdint.h>

namespace kickos::dw_otg
{
    // DS 12.6.3.2; XMC Table 17-21.
    constexpr uintptr_t GOTGCTL = 0x000;
    constexpr uintptr_t GAHBCFG = 0x008;
    constexpr uintptr_t GUSBCFG = 0x00C;
    constexpr uintptr_t GRSTCTL = 0x010;
    constexpr uintptr_t GINTSTS = 0x014;
    constexpr uintptr_t GINTMSK = 0x018;
    constexpr uintptr_t GRXSTSP = 0x020; // a read pops the entry
    constexpr uintptr_t GRXFSIZ = 0x024;
    constexpr uintptr_t GNPTXFSIZ = 0x028; // transmit FIFO 0
    constexpr uintptr_t DCFG = 0x800;
    constexpr uintptr_t DCTL = 0x804;
    constexpr uintptr_t DSTS = 0x808;
    constexpr uintptr_t DIEPMSK = 0x810;
    constexpr uintptr_t DOEPMSK = 0x814;
    constexpr uintptr_t DAINT = 0x818;
    constexpr uintptr_t DAINTMSK = 0x81C;
    constexpr uintptr_t DIEPEMPMSK = 0x834;
    constexpr uintptr_t PCGCCTL = 0xE00;
    constexpr uintptr_t dieptxf(uint32_t fifo) { return 0x104u + 4u * (fifo - 1u); } // from FIFO 1
    constexpr uintptr_t diepctl(uint32_t ep) { return 0x900u + 0x20u * ep; }
    constexpr uintptr_t diepint(uint32_t ep) { return 0x908u + 0x20u * ep; }
    constexpr uintptr_t dieptsiz(uint32_t ep) { return 0x910u + 0x20u * ep; }
    constexpr uintptr_t dtxfsts(uint32_t ep) { return 0x918u + 0x20u * ep; }
    constexpr uintptr_t doepctl(uint32_t ep) { return 0xB00u + 0x20u * ep; }
    constexpr uintptr_t doepint(uint32_t ep) { return 0xB08u + 0x20u * ep; }
    constexpr uintptr_t doeptsiz(uint32_t ep) { return 0xB10u + 0x20u * ep; }
    // XMC Table 17-22: a write pushes a word, a read pops one.
    constexpr uintptr_t fifo(uint32_t ep) { return 0x1000u + 0x1000u * ep; }

    // What the size registers hold after a reset, in words, which no value written may exceed (XMC
    // 17.19.1, GRXFSIZ, GNPTXFSIZ, DIEPTXFn).
    constexpr uint32_t RX_FIFO_MAX = 0x600u;
    constexpr uint32_t TX0_FIFO_MAX = 0x20u;
    constexpr uint32_t TXN_FIFO_MAX = 0x600u;
    // The two FIFOs of that reset, side by side. The RAM may be larger.
    constexpr uint32_t FIFO_RAM_WORDS = RX_FIFO_MAX + TX0_FIFO_MAX;

    constexpr uint32_t GOTGCTL_BVALID_OV_EN = 1u << 6;
    constexpr uint32_t GOTGCTL_BVALID_OV_VAL = 1u << 7;

    constexpr uint32_t GAHBCFG_GLBL_INTR = 1u << 0; // 1: the line may rise
    constexpr uint32_t GAHBCFG_TXF_EMPTY = 1u << 7; // DIEPINT_TXF_EMP at an empty FIFO, not at half

    constexpr uint32_t GUSBCFG_PHY_16BIT = 1u << 3;
    constexpr uint32_t GUSBCFG_SRP_CAP = 1u << 8;
    constexpr uint32_t GUSBCFG_HNP_CAP = 1u << 9;
    constexpr uint32_t GUSBCFG_TRD_TIM_SHIFT = 10u;
    constexpr uint32_t GUSBCFG_TRD_TIM_MASK = 0xFu << GUSBCFG_TRD_TIM_SHIFT;
    constexpr uint32_t TRD_TIM_8BIT = 9u;
    constexpr uint32_t TRD_TIM_16BIT = 5u;
    constexpr uint32_t GUSBCFG_FORCE_HOST = 1u << 29;
    constexpr uint32_t GUSBCFG_FORCE_DEVICE = 1u << 30;

    // Both manuals say the core clears CSFT_RST at the end of the reset. This part leaves it to software,
    // and raises CSFT_RST_DONE instead.
    constexpr uint32_t GRSTCTL_CSFT_RST = 1u << 0;
    constexpr uint32_t GRSTCTL_RXF_FLSH = 1u << 4;
    constexpr uint32_t GRSTCTL_TXF_FLSH = 1u << 5;
    constexpr uint32_t GRSTCTL_TXF_NUM_SHIFT = 6u;
    constexpr uint32_t TXF_NUM_ALL = 0x10u;
    constexpr uint32_t GRSTCTL_CSFT_RST_DONE = 1u << 29;
    constexpr uint32_t GRSTCTL_AHB_IDLE = 1u << 31;

    // GINTSTS and GINTMSK.
    constexpr uint32_t GINT_CUR_MOD_HOST = 1u << 0; // GINTSTS alone
    constexpr uint32_t GINT_RXF_LVL = 1u << 4;
    constexpr uint32_t GINT_GOUT_NAK_EFF = 1u << 7;
    constexpr uint32_t GINT_ERLY_SUSP = 1u << 10;
    constexpr uint32_t GINT_USB_SUSP = 1u << 11;
    constexpr uint32_t GINT_USB_RST = 1u << 12;
    constexpr uint32_t GINT_ENUM_DONE = 1u << 13;
    constexpr uint32_t GINT_IEP = 1u << 18;
    constexpr uint32_t GINT_OEP = 1u << 19;
    constexpr uint32_t GINT_WK_UP = 1u << 31;

    // GRXSTSP in device mode.
    constexpr uint32_t RXSTS_EP_MASK = 0xFu;
    constexpr uint32_t RXSTS_COUNT_SHIFT = 4u;
    constexpr uint32_t RXSTS_COUNT_MASK = 0x7FFu;
    constexpr uint32_t RXSTS_STATUS_SHIFT = 17u;
    constexpr uint32_t RXSTS_STATUS_MASK = 0xFu;
    constexpr uint32_t PKT_OUT_DATA = 2u;
    constexpr uint32_t PKT_SETUP_DATA = 6u;

    constexpr uint32_t FIFO_SIZE_SHIFT = 16u; // GNPTXFSIZ and DIEPTXFn: the depth, over the start
    constexpr uint32_t DTXFSTS_SPACE_MASK = 0xFFFFu;

    constexpr uint32_t DCFG_DEV_SPD_MASK = 3u; // 0: high speed where the host has it, else full
    constexpr uint32_t DCFG_NZ_STS_OUT_HSHK = 1u << 2;
    constexpr uint32_t DCFG_DEV_ADDR_SHIFT = 4u;
    constexpr uint32_t DCFG_DEV_ADDR_MASK = 0x7Fu << DCFG_DEV_ADDR_SHIFT;
    constexpr uint32_t DCFG_DESC_DMA = 1u << 23;

    constexpr uint32_t DCTL_SFT_DISCON = 1u << 1; // the core's reset leaves it
    constexpr uint32_t DCTL_SG_OUT_NAK = 1u << 9;
    constexpr uint32_t DCTL_CG_OUT_NAK = 1u << 10;

    constexpr uint32_t DSTS_SUSP_STS = 1u << 0;
    constexpr uint32_t DSTS_ENUM_SPD_MASK = 3u << 1; // 0: high speed
    constexpr uint32_t DSTS_ERRTIC_ERR = 1u << 3;

    // DAINT and DAINTMSK.
    constexpr uint32_t daint_in(uint32_t ep) { return 1u << ep; }
    constexpr uint32_t daint_out(uint32_t ep) { return 1u << (16u + ep); }

    // DIEPINTn with DIEPMSK, and DOEPINTn with DOEPMSK.
    constexpr uint32_t EPINT_XFER_COMPL = 1u << 0;
    constexpr uint32_t EPINT_EP_DISBLD = 1u << 1;
    constexpr uint32_t DIEPINT_TIMEOUT = 1u << 3; // control endpoints alone
    constexpr uint32_t DIEPINT_NAK_EFF = 1u << 6;
    constexpr uint32_t DIEPINT_TXF_EMP = 1u << 7; // gated by DIEPEMPMSK, not by DIEPMSK
    constexpr uint32_t DOEPINT_SETUP = 1u << 3;
    constexpr uint32_t DOEPINT_BBLE_ERR = 1u << 12;

    // DIEPCTLn and DOEPCTLn. Endpoint 0's packet size is a code, 0 for 64 bytes.
    constexpr uint32_t EPCTL_MPS_MASK = 0x7FFu;
    constexpr uint32_t EPCTL_USB_ACT_EP = 1u << 15;
    constexpr uint32_t EPCTL_TYPE_SHIFT = 18u;
    constexpr uint32_t EPCTL_STALL = 1u << 21;
    constexpr uint32_t EPCTL_TXF_NUM_SHIFT = 22u;
    constexpr uint32_t EPCTL_CNAK = 1u << 26;
    constexpr uint32_t EPCTL_SNAK = 1u << 27;
    constexpr uint32_t EPCTL_SET_D0_PID = 1u << 28;
    constexpr uint32_t EPCTL_EP_DIS = 1u << 30;
    constexpr uint32_t EPCTL_EP_ENA = 1u << 31;

    // DIEPTSIZn and DOEPTSIZn, the size in the low bits.
    constexpr uint32_t TSIZ_ONE_PACKET = 1u << 19;
    constexpr uint32_t DOEPTSIZ0_SUP_CNT_3 = 3u << 29;

    constexpr uint32_t PCGCCTL_STOP_PCLK = 1u << 0;
    constexpr uint32_t PCGCCTL_GATE_HCLK = 1u << 1;
}

#endif
