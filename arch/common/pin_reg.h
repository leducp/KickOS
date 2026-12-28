// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The register accesses of the pin interrupt backends. tests/unit/pinirq puts its own header of this
// name first, whose registers behave as the chip's.

#ifndef KICKOS_ARCH_COMMON_PIN_REG_H
#define KICKOS_ARCH_COMMON_PIN_REG_H

#include <stdint.h>

#if defined(__aarch64__)
#include "a53.h"
#elif defined(__riscv) and __riscv_xlen == 64
#include <rv64_layout.ld.h>
#endif

namespace kickos::pinreg
{
    inline uint32_t volatile* reg(uintptr_t at)
    {
#if defined(__aarch64__)
        return kickos::arm64::r32p(at);
#elif defined(__riscv) and __riscv_xlen == 64
        return reinterpret_cast<uint32_t volatile*>(KICKOS_RV64_VA_BASE + at);
#else
        return reinterpret_cast<uint32_t volatile*>(at);
#endif
    }

    inline uint32_t read(uintptr_t at)
    {
        return *reg(at);
    }

    inline void write(uintptr_t at, uint32_t value)
    {
        *reg(at) = value;
    }

    // Byte registers, on a chip without the kernel's own half of the address space.
    inline uint32_t read8(uintptr_t at)
    {
        return *reinterpret_cast<uint8_t volatile*>(at);
    }

    inline void write8(uintptr_t at, uint32_t value)
    {
        *reinterpret_cast<uint8_t volatile*>(at) = static_cast<uint8_t>(value);
    }

    // Ahead of an open: the write by which the holder quieted what drives the pin lands first, which
    // two peripherals need a barrier for here (Arm DDI 0487 M.b, B2.10.2.2; RISC-V Unprivileged ISA
    // 20260120, A.4.2), as arch_irq_unmask has it.
    inline void settle()
    {
#if defined(__aarch64__)
        __asm volatile("dsb sy" ::: "memory");
#elif defined(__riscv)
        __asm volatile("fence iorw, iorw" ::: "memory");
#endif
    }

    inline void change(uintptr_t at, uint32_t mask, uint32_t value)
    {
        write(at, (read(at) & ~mask) | (value & mask));
    }
}

#endif
