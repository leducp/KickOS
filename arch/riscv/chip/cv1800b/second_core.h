// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The start of the CV1800B's second C906. Its reset is SOFT_CPU_RSTN bit 6, CPUSYS2 (CV1800B/CV1801B
// preliminary datasheet, 3.1.3). The two registers of SEC_SYS are in no document: measured on the part,
// mrvbr reads the start address back, and without the enable the core stays silent.

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_SECOND_CORE_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_SECOND_CORE_H

#include <kickos/chip_mmap.h>
#include <kickos/io/mmio.h>

#include <stdint.h>

namespace kickos::cv1800b::second_core
{
    // NEVER WRITE A 1 TO BITS 0 TO 7 OF ENABLE: they stay set until the chip resets (measured).
    constexpr uintptr_t ENABLE = mmap::SEC_SYS_BASE + 0x04;
    constexpr uint32_t ENABLE_SECOND = 1u << 13;
    constexpr uintptr_t START_LOW = mmap::SEC_SYS_BASE + 0x20;
    constexpr uintptr_t START_HIGH = mmap::SEC_SYS_BASE + 0x24;

    constexpr uintptr_t SOFT_CPU_RSTN = mmap::RSTGEN_BASE + 0x24;
    constexpr uint32_t RSTN_CPUSYS2 = 1u << 6; // 0: in reset

    inline void device_order(void)
    {
#if defined(__riscv)
        __asm volatile("fence iorw, iorw" ::: "memory");
#endif
    }

    // Everything written for the core before the call is ahead of its first fetch. `at` is where the
    // kernel reaches physical address 0. False, and no write, for a core a loader has started already.
    inline bool start(uintptr_t at, uint64_t entry)
    {
        if ((r32(at + SOFT_CPU_RSTN) & RSTN_CPUSYS2) != 0u)
        {
            return false;
        }
        device_order();
        r32(at + START_LOW) = static_cast<uint32_t>(entry);
        r32(at + START_HIGH) = static_cast<uint32_t>(entry >> 32);
        r32(at + ENABLE) = ENABLE_SECOND;
        device_order();
        r32(at + SOFT_CPU_RSTN) = r32(at + SOFT_CPU_RSTN) | RSTN_CPUSYS2;
        return true;
    }
}

#endif
