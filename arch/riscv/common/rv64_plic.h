// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One context of a PLIC: its enables, its threshold and its claim, and the kernel's lines over
// them. Register facts: RISC-V Platform-Level Interrupt Controller Specification 1.0.0, chapters
// 3 (memory map) and 4 to 9.

#ifndef KICKOS_ARCH_RISCV_COMMON_RV64_PLIC_H
#define KICKOS_ARCH_RISCV_COMMON_RV64_PLIC_H

#include <kickos/io/mmio.h>

#include <stdint.h>

namespace kickos::rv64::plic
{
    constexpr uintptr_t PRIORITY = 0x000000;
    constexpr uintptr_t ENABLE = 0x002000;
    constexpr uintptr_t CONTEXT = 0x200000;
    constexpr uintptr_t ENABLE_STRIDE = 0x80;
    constexpr uintptr_t CONTEXT_STRIDE = 0x1000;
    constexpr uintptr_t THRESHOLD = 0;
    constexpr uintptr_t CLAIM = 4;

    // Orders every device write made before it ahead of the stores that follow it: stores to
    // two I/O regions are ordered by no rule of their own (RISC-V Unprivileged ISA 20260120,
    // sections 2.7 and A.4.2; Privileged ISA 20260120, section 3.6.5).
    inline void io_barrier(void)
    {
#if defined(__riscv)
        __asm volatile("fence o,o" ::: "memory");
#endif
    }

    // A context's enable words are written by its own hart alone, interrupts masked.
    [[gnu::hot]]
    inline void gate(uintptr_t base, uint32_t context, uint32_t source, bool open)
    {
        uintptr_t const word = base + ENABLE + ENABLE_STRIDE * context + 4u * (source / 32u);
        uint32_t const bit = 1u << (source % 32u);
        if (open)
        {
            io_barrier();
            r32(word) = r32(word) | bit;
        }
        else
        {
            r32(word) = r32(word) & ~bit;
        }
    }

    inline void threshold_set(uintptr_t base, uint32_t context, uint32_t priority)
    {
        r32(base + CONTEXT + CONTEXT_STRIDE * context + THRESHOLD) = priority;
    }

    // Ignored for a source this context has disabled, whose gateway then forwards nothing again
    // (chapter 9), and not checked against a claim.
    inline void complete_enabled(uintptr_t base, uint32_t context, uint32_t source)
    {
        r32(base + CONTEXT + CONTEXT_STRIDE * context + CLAIM) = source;
    }

    inline void context_clear(uintptr_t base, uint32_t context, uint32_t sources)
    {
        for (uint32_t word = 0; word <= sources / 32u; word++)
        {
            r32(base + ENABLE + ENABLE_STRIDE * context + 4u * word) = 0;
        }
        threshold_set(base, context, 0);
    }

    // Sources 1 to `lines` - 1 are the kernel's lines; `sources` is the highest source the part
    // has. Whatever ran before may have left any of them enabled here at a priority that
    // interrupts, or a kernel line claimed and its gateway shut, so each kernel line is sent a
    // completion. Every kernel line gets priority 1: lines pending together are claimed lowest
    // source first.
    inline void init(uintptr_t base, uint32_t context, uint32_t lines, uint32_t sources)
    {
        for (uint32_t source = 1; source <= sources; source++)
        {
            uint32_t priority = 0; // never interrupts
            if (source < lines)
            {
                priority = 1;
            }
            r32(base + PRIORITY + 4u * source) = priority;
        }
        context_clear(base, context, sources);
        for (uint32_t source = 1; source < lines and source <= sources; source++)
        {
            gate(base, context, source, true);
            complete_enabled(base, context, source);
            gate(base, context, source, false);
        }
    }

    inline bool is_line(uint32_t lines, int line)
    {
        return line > 0 and static_cast<uint32_t>(line) < lines;
    }

    // A source is enabled in the calling hart's context alone, so every mask and unmask of a
    // line must run on the core the line is routed to.
    inline void line_mask(uintptr_t base, uint32_t context, uint32_t lines, int line)
    {
        if (is_line(lines, line))
        {
            gate(base, context, static_cast<uint32_t>(line), false);
        }
    }

    // Opens the line, then completes it, claimed or not. IN THAT ORDER: QEMU looks for a pending
    // source again at a completion and not at an enable, so a request that came while the line was
    // masked would interrupt nobody.
    inline void line_unmask(uintptr_t base, uint32_t context, uint32_t lines, int line)
    {
        if (is_line(lines, line))
        {
            uint32_t const source = static_cast<uint32_t>(line);
            gate(base, context, source, true);
            complete_enabled(base, context, source);
        }
    }

    // The line a supervisor external interrupt is for, or 0. ITS COMPLETION IS LEFT TO ITS
    // DRIVER'S REARM, line_unmask: written here, a level source its driver has not yet quieted is
    // forwarded again and interrupts once more for nothing.
    inline int line_take(uintptr_t base, uint32_t context)
    {
        return static_cast<int>(r32(base + CONTEXT + CONTEXT_STRIDE * context + CLAIM));
    }
}

#endif
