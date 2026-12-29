// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Synopsys DesignWare MAC with its own DMA, the generation whose DMA registers start at 0x1000: the
// registers, and the descriptors of four words. XMC4700/XMC4800 Reference Manual V1.3, 15.6. What differs is the
// chip's <regs/dw_mac.h>.
//
// A block has one of two descriptors, as HW_FEATURE.ENHDESSEL says (p.15-331): the default one (Tables 15-4 to 15-12)
// or the enhanced one (15-19 to 15-28).

#ifndef KICKOS_SYSTEM_DRIVER_DW_MAC_DW_MAC_REGS_H
#define KICKOS_SYSTEM_DRIVER_DW_MAC_DW_MAC_REGS_H

#include <regs/dw_mac.h>

#include <stdint.h>

namespace kickos::dw_mac
{
    constexpr uintptr_t MAC_CONFIGURATION = 0x0000;
    constexpr uintptr_t MAC_FRAME_FILTER = 0x0004;
    constexpr uintptr_t MII_ADDRESS = 0x0010;
    constexpr uintptr_t MII_DATA = 0x0014;
    constexpr uintptr_t MAC_DEBUG = 0x0024;
    constexpr uintptr_t INTERRUPT_MASK = 0x003C;
    constexpr uintptr_t MAC_ADDRESS0_HIGH = 0x0040;
    constexpr uintptr_t MAC_ADDRESS0_LOW = 0x0044;
    constexpr uintptr_t MMC_RECEIVE_INTERRUPT_MASK = 0x010C;
    constexpr uintptr_t MMC_TRANSMIT_INTERRUPT_MASK = 0x0110;
    constexpr uintptr_t MMC_IPC_RECEIVE_INTERRUPT_MASK = 0x0200;
    constexpr uintptr_t BUS_MODE = 0x1000;
    constexpr uintptr_t TRANSMIT_POLL_DEMAND = 0x1004;
    constexpr uintptr_t RECEIVE_POLL_DEMAND = 0x1008;
    constexpr uintptr_t RECEIVE_LIST = 0x100C;
    constexpr uintptr_t TRANSMIT_LIST = 0x1010;
    constexpr uintptr_t STATUS = 0x1014; // write 1 to clear, bits 16:0
    constexpr uintptr_t OPERATION_MODE = 0x1018;
    constexpr uintptr_t INTERRUPT_ENABLE = 0x101C; // as STATUS
    constexpr uintptr_t RECEIVE_WATCHDOG = 0x1024;
    constexpr uint32_t SPAN = 0x105C;

    constexpr uint32_t CFG_TWOKPE = 1u << 27; // else an untagged frame past 1518 bytes, FCS and all, is an error
    constexpr uint32_t CFG_FES = 1u << 14; // 100 Mbit/s, not 10
    constexpr uint32_t CFG_DO = 1u << 13;  // hears none of its own in half duplex
    constexpr uint32_t CFG_LM = 1u << 12;
    constexpr uint32_t CFG_DM = 1u << 11; // full duplex
    constexpr uint32_t CFG_TE = 1u << 3;
    constexpr uint32_t CFG_RE = 1u << 2;

    constexpr uint32_t FILTER_PM = 1u << 4; // every group
    constexpr uint32_t FILTER_PR = 1u << 0;

    constexpr uint32_t MII_PA_SHIFT = 11;
    constexpr uint32_t MII_MR_SHIFT = 6;
    constexpr uint32_t MII_CR_SHIFT = 2;
    constexpr uint32_t MII_WRITE = 1u << 1;
    constexpr uint32_t MII_BUSY = 1u << 0;
    constexpr uint32_t MII_DATA_MASK = 0xFFFFu;

    // DEBUG: a frame moves through the MII, either way.
    constexpr uint32_t DEBUG_MII_BUSY = 1u << 16 | 1u << 0;

    constexpr uint32_t INTERRUPT_MASK_ALL = 1u << 9 | 1u << 3;

    constexpr uint32_t BUS_SWR = 1u << 0;

    constexpr uint32_t ST_NIS = 1u << 16;
    constexpr uint32_t ST_AIS = 1u << 15;
    constexpr uint32_t ST_FBI = 1u << 13;
    constexpr uint32_t ST_RI = 1u << 6;
    constexpr uint32_t ST_TU = 1u << 2;
    constexpr uint32_t ST_TI = 1u << 0;
    constexpr uint32_t ST_TS = 7u << 20; // 0: the transmit DMA is stopped
    constexpr uint32_t ST_RS = 7u << 17; // and the receive one

    constexpr uint32_t OP_RSF = 1u << 25; // a received frame leaves the FIFO once it is whole
    constexpr uint32_t OP_DFF = 1u << 24; // and waits there for a buffer, or is dropped at once
    constexpr uint32_t OP_TSF = 1u << 21; // one to send goes once the FIFO holds it whole
    constexpr uint32_t OP_ST = 1u << 13;
    constexpr uint32_t OP_FEF = 1u << 7; // damaged frames are given too
    constexpr uint32_t OP_OSF = 1u << 2;
    constexpr uint32_t OP_SR = 1u << 1;

    constexpr uint32_t WATCHDOG_MAX = 255;

    // A descriptor, by 32-bit word.
    constexpr uint32_t BD_WORDS = 4;
    constexpr uint32_t BD_STATUS = 0;
    constexpr uint32_t BD_CONTROL = 1;
    constexpr uint32_t BD_BUFFER = 2;

    constexpr uint32_t OWN = 1u << 31; // of a status, either way
    constexpr uint32_t ES = 1u << 15;

    constexpr uint32_t RX_LENGTH_SHIFT = 16;
    constexpr uint32_t RX_LENGTH_MASK = 0x3FFFu;
    constexpr uint32_t RX_FS = 1u << 9;
    constexpr uint32_t RX_LS = 1u << 8;
    constexpr uint32_t RXC_DIC = 1u << 31; // raises no interrupt

    // What differs between the two descriptors.
    struct Layout
    {
        uint32_t rxc_rer; // the last of the ring
        uint32_t tx_word; // which word of a transmit descriptor the flags below are in
        uint32_t tx_ic;   // interrupts
        uint32_t tx_ls;
        uint32_t tx_fs;
        uint32_t tx_ter; // the last of the ring
    };
    constexpr Layout DEFAULT = {1u << 25, BD_CONTROL, 1u << 31, 1u << 30, 1u << 29, 1u << 25};
    constexpr Layout ENHANCED = {1u << 15, BD_STATUS, 1u << 30, 1u << 29, 1u << 28, 1u << 21};

    constexpr Layout layout_of(bool enhanced)
    {
        if (enhanced)
        {
            return ENHANCED;
        }
        return DEFAULT;
    }

    constexpr Layout BD = layout_of(ENHANCED_DESCRIPTORS);
}

#endif
