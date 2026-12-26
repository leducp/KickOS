// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ESP32-C6 interrupt matrix registers. Each source's MAP register [4:0] selects the target CPU
// interrupt ID; writing 0 disables the source.

#ifndef KICKOS_ARCH_RISCV_CHIP_ESP32C6_REGS_INTMTX_H
#define KICKOS_ARCH_RISCV_CHIP_ESP32C6_REGS_INTMTX_H

#include <kickos/chip_mmap.h>

#include <stdint.h>

namespace kickos::esp32c6::reg::intmtx
{
    constexpr uintptr_t PMU_MAP = mmap::INTMTX_BASE + 0x34u;
    // Every source's map register, its CPU interrupt at 4:0 (Register 10.59, p.392).
    constexpr uintptr_t MAP_FIRST = PMU_MAP;
    constexpr uintptr_t MAP_LAST = mmap::INTMTX_BASE + 0x130u;
    constexpr uint32_t MAP_CPU_INT_MASK = 0x1Fu;
    // The APM paths' sources (Table 10.3-1, pp.381-382; Reg 10.8-10.9, 10.19-10.23, p.391).
    constexpr uintptr_t LP_APM_M0_MAP = mmap::INTMTX_BASE + 0x50u;  // source 20
    constexpr uintptr_t LP_APM_M1_MAP = mmap::INTMTX_BASE + 0x54u;  // source 21
    constexpr uintptr_t HP_APM_M0_MAP = mmap::INTMTX_BASE + 0x8Cu;  // sources 35 to 38
    constexpr uintptr_t HP_APM_M1_MAP = mmap::INTMTX_BASE + 0x90u;
    constexpr uintptr_t HP_APM_M2_MAP = mmap::INTMTX_BASE + 0x94u;
    constexpr uintptr_t HP_APM_M3_MAP = mmap::INTMTX_BASE + 0x98u;
    constexpr uintptr_t LP_APM0_MAP = mmap::INTMTX_BASE + 0x9Cu;    // source 39
    constexpr uintptr_t FROM_CPU_0_MAP = mmap::INTMTX_BASE + 0x58u; // [4:0]=target CPU int
    constexpr uintptr_t GPIO_MAP = mmap::INTMTX_BASE + 0x78u;       // source 30 (Register 10.17)
    constexpr uintptr_t UART0_MAP = mmap::INTMTX_BASE + 0xACu;      // route UART0 -> CPU int
    constexpr uintptr_t UART1_MAP = mmap::INTMTX_BASE + 0xB0u;      // Register 10.28, p.382
    // Whether sources 0 to 31 and 32 to 63 assert, one bit each (Registers 10.60-10.61, p.393). The
    // TRM prints 0 as triggered; 1 is what the silicon sets for an asserted source.
    constexpr uintptr_t INT_STATUS_0 = mmap::INTMTX_BASE + 0x134u;
    constexpr uintptr_t INT_STATUS_1 = mmap::INTMTX_BASE + 0x138u;
    constexpr uint32_t GPIO_STATUS_0 = 1u << 30; // GPIO_INTERRUPT_PRO
    // UART0_INTR and UART1_INTR, sources 43 and 44 (Table 10.3-1, p.382).
    constexpr uint32_t UART0_STATUS_1 = 1u << 11;
    constexpr uint32_t UART1_STATUS_1 = 1u << 12;
}

#endif
