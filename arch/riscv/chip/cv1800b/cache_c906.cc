// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The C906's data cache by address, arch.h's flush and invalidate. XuanTie C906 user manual
// (openc906, 2024-06-27): 7.2 for the line, 15.1.3 and 15.1.11 for the instructions, 13.3.2 for the
// barrier after them.
//
// BY PHYSICAL ADDRESS: by a virtual one that is mapped uncached, the instructions of 15.1.2 and 15.1.10
// leave the line as it is (measured; the manual does not say).

#include <kickos/arch/arch.h>

#include <stddef.h>
#include <stdint.h>

#include "boot_layout.ld.h"

namespace
{
    constexpr uintptr_t LINE = 64;

    void clean(uintptr_t line)
    {
        __asm volatile(".option push\n\t.option arch, +xtheadcmo\n\tth.dcache.cpa %0\n\t.option pop"
                       :: "r"(line) : "memory");
    }

    void clean_invalidate(uintptr_t line)
    {
        __asm volatile(".option push\n\t.option arch, +xtheadcmo\n\tth.dcache.cipa %0\n\t.option pop"
                       :: "r"(line) : "memory");
    }

    void complete()
    {
        __asm volatile(".option push\n\t.option arch, +xtheadsync\n\tth.sync.s\n\t.option pop"
                       ::: "memory");
    }

    template <void OP(uintptr_t)>
    void each_line(void const* addr, size_t bytes)
    {
        uintptr_t const a = reinterpret_cast<uintptr_t>(addr);
        if (bytes == 0 or bytes > UINTPTR_MAX - a)
        {
            return;
        }
        for (uintptr_t p = a & ~(LINE - 1u); p < a + bytes; p += LINE)
        {
            OP(p - KICKOS_RV64_VA_BASE);
        }
        complete();
    }
}

extern "C"
{

void arch_dcache_flush(void const* addr, size_t bytes)
{
    each_line<clean>(addr, bytes);
}

// Cleaned too: the first and the last line hold bytes of the buffer's neighbours.
void arch_dcache_invalidate(void* addr, size_t bytes)
{
    each_line<clean_invalidate>(addr, bytes);
}

}
