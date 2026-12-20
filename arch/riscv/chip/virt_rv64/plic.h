// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One context of a PLIC: its enables, its threshold and its claim, and the kernel's lines over
// them. Register facts: RISC-V Platform-Level Interrupt Controller Specification 1.0.0, chapters
// 3 (memory map) and 4 to 9.

#ifndef KICKOS_ARCH_RISCV_CHIP_VIRT_RV64_PLIC_H
#define KICKOS_ARCH_RISCV_CHIP_VIRT_RV64_PLIC_H

#include <kickos/io/mmio.h>

#include <stdint.h>

namespace kickos::virt_rv64::plic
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

    inline bool enabled(uintptr_t base, uint32_t context, uint32_t source)
    {
        uintptr_t const word = base + ENABLE + ENABLE_STRIDE * context + 4u * (source / 32u);
        return (r32(word) & (1u << (source % 32u))) != 0u;
    }

    // Only for a source this context has enabled.
    inline void complete_enabled(uintptr_t base, uint32_t context, uint32_t source)
    {
        r32(base + CONTEXT + CONTEXT_STRIDE * context + CLAIM) = source;
    }

    // A completion written for a source this context has disabled is ignored (chapter 9), and
    // the source's gateway then forwards nothing again: a gated source is opened for the write
    // alone, as Linux's drivers/irqchip/irq-sifive-plic.c does.
    // always_inline: a frame of its own here deepens the kernel stack's deepest chain.
    inline __attribute__((always_inline)) void complete(uintptr_t base, uint32_t context,
                                                         uint32_t source)
    {
        if (enabled(base, context, source))
        {
            io_barrier(); // the completion forwards a source its device still asserts
            complete_enabled(base, context, source);
            return;
        }
        gate(base, context, source, true);
        complete_enabled(base, context, source);
        gate(base, context, source, false);
    }

    // Sources 1 to `lines` - 1 are the kernel's lines; `sources` is the highest source the part
    // has. Whatever ran before may have left any of them enabled here at a priority that
    // interrupts, or a kernel line claimed and its gateway shut: a completion is not checked
    // against a claim (chapter 9), so each kernel line is sent one. Every kernel line gets
    // priority 1: lines pending together are claimed lowest source first.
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
        for (uint32_t word = 0; word <= sources / 32u; word++)
        {
            r32(base + ENABLE + ENABLE_STRIDE * context + 4u * word) = 0;
        }
        threshold_set(base, context, 0);
        for (uint32_t source = 1; source < lines and source <= sources; source++)
        {
            complete(base, context, source);
        }
    }

    // The claimed line, or 0, ITS COMPLETION LEFT TO THE CALLER: written here, a level source
    // its driver has not yet quieted is forwarded again and interrupts once more for nothing.
    inline uint32_t take(uintptr_t base, uint32_t context, uint32_t lines)
    {
        uint32_t const source = r32(base + CONTEXT + CONTEXT_STRIDE * context + CLAIM);
        if (source == 0)
        {
            return 0;
        }
        if (source >= lines)
        {
            complete(base, context, source);
            gate(base, context, source, false); // no line masks it
            return 0;
        }
        return source;
    }

    inline bool is_line(uint32_t lines, int line)
    {
        return line > 0 and static_cast<uint32_t>(line) < lines;
    }

    // `owed` holds one bit for each line claimed and not yet completed, for every context: a
    // bit is set by the hart that claims the line and taken by the one that rearms it.
    inline void owed_set(uint32_t* owed, uint32_t line)
    {
        uint32_t const bit = 1u << line;
#if defined(__riscv)
        __asm volatile("amoor.w zero, %0, (%1)" ::"r"(bit), "r"(owed) : "memory");
#else
        *owed = *owed | bit;
#endif
    }

    // Whether the completion of `line` was owed, the debt taken.
    inline bool owed_take(uint32_t* owed, uint32_t line)
    {
        uint32_t const bit = 1u << line;
        uint32_t old = 0;
#if defined(__riscv)
        __asm volatile("amoand.w %0, %1, (%2)" : "=&r"(old) : "r"(~bit), "r"(owed) : "memory");
#else
        old = *owed;
        *owed = old & ~bit;
#endif
        return (old & bit) != 0u;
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

    // Completes the claim of a line rearmed by its unmask alone, an edge line.
    inline void line_unmask(uintptr_t base, uint32_t context, uint32_t lines, uint32_t* owed,
                            int line)
    {
        if (not is_line(lines, line))
        {
            return;
        }
        uint32_t const source = static_cast<uint32_t>(line);
        gate(base, context, source, true);
        if (owed_take(owed, source))
        {
            complete_enabled(base, context, source);
        }
    }

    // A level line's rearm clears before it unmasks, so its claim is completed here, masked. A
    // request already forwarded stays pending: only a claim takes it back (chapter 5).
    inline void line_clear_pending(uintptr_t base, uint32_t context, uint32_t lines,
                                   uint32_t* owed, int line)
    {
        if (not is_line(lines, line))
        {
            return;
        }
        uint32_t const source = static_cast<uint32_t>(line);
        if (owed_take(owed, source))
        {
            complete(base, context, source);
        }
    }

    // The line a supervisor external interrupt is for, or 0. Its completion is owed until its
    // driver's rearm: line_clear_pending or line_unmask, whichever comes first.
    inline int line_take(uintptr_t base, uint32_t context, uint32_t lines, uint32_t* owed)
    {
        uint32_t const line = take(base, context, lines);
        if (line != 0u)
        {
            owed_set(owed, line);
        }
        return static_cast<int>(line);
    }
}

#endif
