// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ESP32-C6 PMU registers the AMP doorbell and the LP node's stop drive (TRM v1.2, 12.9.1 PMU
// Register Summary).

#ifndef KICKOS_ARCH_RISCV_CHIP_ESP32C6_REGS_PMU_H
#define KICKOS_ARCH_RISCV_CHIP_ESP32C6_REGS_PMU_H

#include <kickos/chip_mmap.h>

#include <stdint.h>

namespace kickos::esp32c6::reg::pmu
{
    // PMU_SW_INT_ENA (Reg 12.48, p.472), the HP side of the LP CPU's doorbell.
    constexpr uintptr_t HP_INT_ENA = mmap::PMU_BASE + 0x164u;
    constexpr uint32_t HP_SW_INT = 1u << 29;
    constexpr uintptr_t HP_INT_CLR = mmap::PMU_BASE + 0x168u;
    constexpr uintptr_t LP_INT_ST = mmap::PMU_BASE + 0x170u;
    // PMU_HP_SW_TRIGGER_INT_ENA (Reg 12.52, p.474).
    constexpr uintptr_t LP_INT_ENA = mmap::PMU_BASE + 0x174u;
    constexpr uint32_t LP_HP_SW_TRIGGER_INT = 1u << 31;
    constexpr uintptr_t LP_INT_CLR = mmap::PMU_BASE + 0x178u;
    // PMU_HP_TRIGGER_LP (Reg 12.56, p.477).
    constexpr uintptr_t HP_LP_CPU_COMM = mmap::PMU_BASE + 0x184u;
    constexpr uint32_t HP_TRIGGER_LP = 1u << 31;

    // The LP CPU's sleep flow (3.9.2, p.128), PWR0 (Reg 12.54, p.476) and PWR1 (Reg 12.55, p.477),
    // whose SLEEP_REQ is write-trigger and reads 0. The HP CPU's request stops the LP CPU too
    // (witnessed on silicon, stated nowhere in the TRM), and no register reports that it has.
    // Fig 3.9-1 and Reg 12.54 disagree on BYPASS_INTR_EN's sense.
    constexpr uintptr_t LP_CPU_PWR0 = mmap::PMU_BASE + 0x17Cu;
    constexpr uintptr_t LP_CPU_PWR1 = mmap::PMU_BASE + 0x180u;
    constexpr uint32_t LP_CPU_SLP_STALL_EN = 1u << 29;
    constexpr uint32_t LP_CPU_SLP_RESET_EN = 1u << 30;
    constexpr uint32_t LP_CPU_SLP_BYPASS_INTR_EN = 1u << 31;
    constexpr uint32_t LP_CPU_SLEEP_REQ = 1u << 31;
    constexpr uint32_t LP_CPU_WAKE_HP_TRIGGER = 1u << 0;

    // The LP kernel's words, LP_INT_ST to HP_LP_CPU_COMM: node 1's one PMU row covers no other.
    constexpr uintptr_t LP_KERNEL_FIRST = LP_INT_ST;
    constexpr uintptr_t LP_KERNEL_LAST = HP_LP_CPU_COMM + 3u;
}

#endif
