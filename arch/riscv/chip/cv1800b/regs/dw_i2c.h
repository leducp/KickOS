// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The DW_apb_i2c as the CV1800B seats it. Offsets and bits: CV1800B/CV1801B preliminary datasheet,
// 12.1.6 (overview) and 12.1.7 (registers).
//
// Not in that datasheet: the bits of IC_TX_ABRT_SOURCE, which are the RP2040 datasheet's for the same
// IP (RP-008371-DS-1, Table 482). Its upper half, IC_ENABLE.ABORT and IC_CON bits 7 to 10, which the
// RP2040 has, are reserved here.

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_REGS_DW_I2C_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_REGS_DW_I2C_H

#include <stdint.h>

namespace kickos::dw_i2c
{
    // 12.1.2.
    constexpr uint32_t FIFO_DEPTH = 64u; // each of the two
    constexpr uint32_t RATE_MAX_HZ = 400000u;

    constexpr uintptr_t REG_CON = 0x00;
    constexpr uintptr_t REG_TAR = 0x04;
    constexpr uintptr_t REG_DATA_CMD = 0x10;
    constexpr uintptr_t REG_SS_SCL_HCNT = 0x14;
    constexpr uintptr_t REG_SS_SCL_LCNT = 0x18;
    constexpr uintptr_t REG_FS_SCL_HCNT = 0x1C;
    constexpr uintptr_t REG_FS_SCL_LCNT = 0x20;
    constexpr uintptr_t REG_INTR_MASK = 0x30; // 1: the source interrupts
    constexpr uintptr_t REG_RAW_INTR_STAT = 0x34;
    constexpr uintptr_t REG_TX_TL = 0x3C;
    constexpr uintptr_t REG_CLR_INTR = 0x40; // each REG_CLR clears by a read
    constexpr uintptr_t REG_CLR_TX_ABRT = 0x54;
    constexpr uintptr_t REG_CLR_STOP_DET = 0x60;
    constexpr uintptr_t REG_ENABLE = 0x6C;
    constexpr uintptr_t REG_STATUS = 0x70;
    constexpr uintptr_t REG_TXFLR = 0x74;
    constexpr uintptr_t REG_RXFLR = 0x78;
    constexpr uintptr_t REG_SDA_HOLD = 0x7C;
    constexpr uintptr_t REG_TX_ABRT_SOURCE = 0x80;
    constexpr uintptr_t REG_ENABLE_STATUS = 0x9C;
    constexpr uintptr_t REG_FS_SPKLEN = 0xA0;
    constexpr uint32_t SPAN = 0xA4u;

    constexpr uint32_t CON_MASTER = 1u << 0;
    constexpr uint32_t CON_SPEED_SHIFT = 1u;
    constexpr uint32_t SPEED_STANDARD = 1u;
    constexpr uint32_t SPEED_FAST = 2u;
    constexpr uint32_t CON_10BIT_MASTER = 1u << 4;
    constexpr uint32_t CON_RESTART_EN = 1u << 5;
    constexpr uint32_t CON_SLAVE_DISABLE = 1u << 6;

    constexpr uint32_t DATA_CMD_BYTE = 0xFFu;
    constexpr uint32_t DATA_CMD_READ = 1u << 8;
    constexpr uint32_t DATA_CMD_STOP = 1u << 9;
    constexpr uint32_t DATA_CMD_RESTART = 1u << 10;

    // INTR_MASK and RAW_INTR_STAT.
    constexpr uint32_t INTR_TX_EMPTY = 1u << 4;
    constexpr uint32_t INTR_TX_ABRT = 1u << 6;
    constexpr uint32_t INTR_STOP_DET = 1u << 9;
    constexpr uint32_t INTR_START_DET = 1u << 10;

    constexpr uint32_t ENABLE_ENABLE = 1u << 0;
    constexpr uint32_t ENABLE_STATUS_IC_EN = 1u << 0;
    constexpr uint32_t STATUS_MST_ACTIVITY = 1u << 5;

    constexpr uint32_t ABRT_7B_ADDR_NOACK = 1u << 0;
    constexpr uint32_t ABRT_10ADDR1_NOACK = 1u << 1;
    constexpr uint32_t ABRT_10ADDR2_NOACK = 1u << 2;
    constexpr uint32_t ABRT_TXDATA_NOACK = 1u << 3;
    constexpr uint32_t ABRT_ARB_LOST = 1u << 12;
}

#endif
