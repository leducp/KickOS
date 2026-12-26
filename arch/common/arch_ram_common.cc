// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

// Linker-defined user RAM shared by MCU backends.

#include <kickos/arch/arch.h>
#include <kickos/klink.h>

#include "chip_layout.h"
#include "ram_arena.h"

#include <stddef.h>
#include <stdint.h>

extern "C"
{
    extern unsigned char __kickos_ram_start[];
    extern unsigned char __kickos_ram_end[];
    // Required linker bounds for user-pointer validation without descriptors.
    extern unsigned char __kickos_rom_start[];
    extern unsigned char __kickos_rom_end[];
    extern unsigned char __kickos_sram_start[];
    // The app's own windows, stated empty by a chip that carves none: start == end then,
    // and range_within admits no address.
    extern unsigned char __kickos_app_rom_start[] KICKOS_LINK_BOUND;
    extern unsigned char __kickos_app_rom_end[] KICKOS_LINK_BOUND;
    extern unsigned char __kickos_app_sram_start[] KICKOS_LINK_BOUND;
    extern unsigned char __kickos_app_sram_end[] KICKOS_LINK_BOUND;
}

namespace
{
    // Written under arch_irq_save in arch_ram_alloc.
    kickos::RamArena g_arena;

#ifdef KICKOS_LAYOUT_BANK_LINE
    constexpr uintptr_t BANK_LINE = KICKOS_LAYOUT_BANK_LINE;
#else
    constexpr uintptr_t BANK_LINE = 0;
#endif

#if !KICKOS_MEMORY_ENFORCED
    bool range_within(uintptr_t ptr, uintptr_t end, uintptr_t start, uintptr_t stop)
    {
        return stop > start and ptr >= start and end <= stop;
    }

    // App data, BSS and heap; the arena is checked against the caller's regions instead.
    bool in_static_ram(uintptr_t ptr, uintptr_t end)
    {
        if (range_within(ptr, end, reinterpret_cast<uintptr_t>(__kickos_sram_start),
                         reinterpret_cast<uintptr_t>(__kickos_ram_start)))
        {
            return true;
        }
        return range_within(ptr, end,
                            reinterpret_cast<uintptr_t>(__kickos_app_sram_start),
                            reinterpret_cast<uintptr_t>(__kickos_app_sram_end));
    }

    bool in_code(uintptr_t ptr, uintptr_t end)
    {
        if (range_within(ptr, end, reinterpret_cast<uintptr_t>(__kickos_rom_start),
                         reinterpret_cast<uintptr_t>(__kickos_rom_end)))
        {
            return true;
        }
        return range_within(ptr, end, reinterpret_cast<uintptr_t>(__kickos_app_rom_start),
                            reinterpret_cast<uintptr_t>(__kickos_app_rom_end));
    }
#endif
}

extern "C"
{

uintptr_t arch_ram_base(void)
{
    return reinterpret_cast<uintptr_t>(__kickos_ram_start);
}

size_t arch_ram_size(void)
{
    return static_cast<size_t>(__kickos_ram_end - __kickos_ram_start);
}

void* arch_ram_alloc(size_t size)
{
    if (size == 0)
    {
        return nullptr;
    }
    size_t const rsz = arch_ram_region_size(size);
    size_t const ralign = arch_ram_region_align(size);
    arch_irq_state_t s = arch_irq_save();
    void* const p = kickos::ram_arena_alloc(g_arena, reinterpret_cast<uintptr_t>(__kickos_ram_start),
                                            arch_ram_size(), rsz, ralign, BANK_LINE);
    arch_irq_restore(s);
    return p;
}

void* arch_ram_carve(size_t size, size_t align)
{
    arch_irq_state_t s = arch_irq_save();
    void* const p = kickos::ram_arena_carve(g_arena, reinterpret_cast<uintptr_t>(__kickos_ram_start),
                                            arch_ram_size(), size, align, BANK_LINE);
    arch_irq_restore(s);
    return p;
}

#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
void arch_trace_stamp_id(struct arch_context* ctx, uint16_t id)
{
    ctx->trace_tid = id;
}
#endif

bool arch_user_text_readable(uintptr_t ptr, size_t len)
{
#if KICKOS_MEMORY_ENFORCED
    (void)ptr;
    (void)len;
    return false;
#else
    // The kernel must not dereference holes or device addresses.
    if (len == 0)
    {
        return true;
    }
    uintptr_t const end = ptr + len;
    if (end < ptr)
    {
        return false; // wrap
    }
    if (in_code(ptr, end))
    {
        return true; // code + rodata (empty on a chip that executes from RAM)
    }
    return in_static_ram(ptr, end);
#endif
}

bool arch_user_data_writable(uintptr_t ptr, size_t len)
{
#if KICKOS_MEMORY_ENFORCED
    (void)ptr;
    (void)len;
    return false;
#else
    if (len == 0)
    {
        return true;
    }
    uintptr_t const end = ptr + len;
    if (end < ptr)
    {
        return false; // wrap
    }
    return in_static_ram(ptr, end);
#endif
}

}
