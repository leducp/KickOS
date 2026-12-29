// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// NXP's ENET block: the registers and the enhanced buffer descriptors of its first ring, which are one on
// every chip that has it. IMX8MPRM Rev. 3, 11.6.4.1 and 11.6.2.14; K64P144M120SF5RM Rev. 4, 45.4 and 45.5.14.
// What differs is the chip's <regs/enet.h>.
//
// The descriptor's words are as a little-endian core reads them with ECR.DBSWP set (K64 Tables 45-32 and
// 45-34). The i.MX 8M Plus manual shows the big-endian order alone, and calls DBSWP both the bit of
// little-endian devices and one not to be changed (11.6.4.1.6.3). That chip is little-endian (1.4.4).

#ifndef KICKOS_SYSTEM_DRIVER_ENET_ENET_REGS_H
#define KICKOS_SYSTEM_DRIVER_ENET_ENET_REGS_H

#include <stdint.h>

namespace kickos::enet
{
    constexpr uintptr_t EIR = 0x004; // write 1 to clear
    constexpr uintptr_t EIMR = 0x008;
    constexpr uintptr_t RDAR = 0x010;
    constexpr uintptr_t TDAR = 0x014;
    constexpr uintptr_t ECR = 0x024;
    constexpr uintptr_t MMFR = 0x040;
    constexpr uintptr_t MSCR = 0x044;
    constexpr uintptr_t RCR = 0x084;
    constexpr uintptr_t TCR = 0x0C4;
    constexpr uintptr_t PALR = 0x0E4;
    constexpr uintptr_t PAUR = 0x0E8;
    constexpr uintptr_t TXIC0 = 0x0F0;
    constexpr uintptr_t RXIC0 = 0x100;
    constexpr uintptr_t IAUR = 0x118;
    constexpr uintptr_t IALR = 0x11C;
    constexpr uintptr_t GAUR = 0x120;
    constexpr uintptr_t GALR = 0x124;
    constexpr uintptr_t TFWR = 0x144;
    constexpr uintptr_t RDSR = 0x180;
    constexpr uintptr_t TDSR = 0x184;
    constexpr uintptr_t MRBR = 0x188;
    constexpr uintptr_t FTRL = 0x1B0;
    constexpr uint32_t SPAN = 0x200;

    constexpr uint32_t EIR_TXF = 1u << 27;
    constexpr uint32_t EIR_RXF = 1u << 25;
    constexpr uint32_t EIR_MII = 1u << 23;
    constexpr uint32_t EIR_EBERR = 1u << 22;

    constexpr uint32_t DAR_ACTIVE = 1u << 24;

    constexpr uint32_t ECR_DBSWP = 1u << 8;
    constexpr uint32_t ECR_SPEED = 1u << 5; // 1000 Mbit/s, on a chip that has it
    constexpr uint32_t ECR_EN1588 = 1u << 4; // enhanced descriptors
    constexpr uint32_t ECR_ETHEREN = 1u << 1;
    constexpr uint32_t ECR_RESET = 1u << 0;

    constexpr uint32_t MMFR_ST = 1u << 30;
    constexpr uint32_t MMFR_WRITE = 1u << 28;
    constexpr uint32_t MMFR_READ = 2u << 28;
    constexpr uint32_t MMFR_PA_SHIFT = 23;
    constexpr uint32_t MMFR_RA_SHIFT = 18;
    constexpr uint32_t MMFR_TA = 2u << 16;
    constexpr uint32_t MMFR_DATA = 0xFFFFu;

    constexpr uint32_t MSCR_HOLDTIME_SHIFT = 8;
    constexpr uint32_t MSCR_HOLDTIME_MAX = 7;
    constexpr uint32_t MSCR_SPEED_SHIFT = 1;
    constexpr uint32_t MSCR_SPEED_MAX = 63;

    constexpr uint32_t RCR_MAX_FL_SHIFT = 16;
    constexpr uint32_t RCR_RMII_10T = 1u << 9;
    constexpr uint32_t RCR_RMII_MODE = 1u << 8;
    constexpr uint32_t RCR_RGMII_EN = 1u << 6;
    constexpr uint32_t RCR_PROM = 1u << 3;
    constexpr uint32_t RCR_MII_MODE = 1u << 2;
    constexpr uint32_t RCR_DRT = 1u << 1;
    constexpr uint32_t RCR_LOOP = 1u << 0;

    constexpr uint32_t TCR_FDEN = 1u << 2;

    constexpr uint32_t TFWR_STRFWD = 1u << 8;

    constexpr uint32_t IC_EN = 1u << 31;
    constexpr uint32_t IC_SYSTEM_CLOCK = 1u << 30;
    constexpr uint32_t IC_FRAMES_SHIFT = 20;
    constexpr uint32_t IC_FRAMES_MAX = 255;
    constexpr uint32_t IC_TICKS_MAX = 0xFFFF;
    constexpr uint32_t IC_TICK_CLOCKS = 64;

    // A descriptor, by 32-bit word.
    constexpr uint32_t BD_WORDS = 8;
    constexpr uint32_t BD_STATUS = 0; // the length in 15:0
    constexpr uint32_t BD_BUFFER = 1;
    constexpr uint32_t BD_CONTROL = 2;
    constexpr uint32_t BD_CHECKSUM = 3;
    constexpr uint32_t BD_UPDATE = 4;

    constexpr uint32_t RX_E = 1u << 31;
    constexpr uint32_t RX_W = 1u << 29;
    constexpr uint32_t RX_L = 1u << 27;
    constexpr uint32_t RX_LG = 1u << 21;
    constexpr uint32_t RX_NO = 1u << 20;
    constexpr uint32_t RX_CR = 1u << 18;
    constexpr uint32_t RX_OV = 1u << 17;
    constexpr uint32_t RX_TR = 1u << 16;
    constexpr uint32_t RXC_ME = 1u << 31;
    constexpr uint32_t RXC_PE = 1u << 26;
    constexpr uint32_t RXC_CE = 1u << 25;
    constexpr uint32_t RXC_INT = 1u << 23;

    constexpr uint32_t TX_R = 1u << 31;
    constexpr uint32_t TX_W = 1u << 29;
    constexpr uint32_t TX_L = 1u << 27;
    constexpr uint32_t TX_TC = 1u << 26;
    constexpr uint32_t TXC_INT = 1u << 30;
    constexpr uint32_t TXC_TXE = 1u << 15;

    constexpr uint32_t LENGTH_MASK = 0xFFFFu;
}

#endif
