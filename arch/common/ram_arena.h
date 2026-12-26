// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_ARCH_COMMON_RAM_ARENA_H
#define KICKOS_ARCH_COMMON_RAM_ARENA_H

#include <stddef.h>
#include <stdint.h>

// The bump allocator under arch_ram_alloc, with one free range kept: the alignment run-up a block
// skipped, which the next block that fits it takes. Blocks are never freed. The tasks' ranges come
// off the other end (ram_arena_carve). Replayed exactly by arch/common/boot_arena.ld.h,
// tools/compose/kickos_compose/region.py (ArenaModel) and emit.py.
namespace kickos
{
    struct RamArena
    {
        size_t used = 0;
        size_t gap_off = 0;
        size_t gap_len = 0;
        size_t held = 0; // what ram_arena_carve took, from the top down
        // The largest piece an alignment made it skip, which the next range that fits it takes.
        size_t spare_off = 0;
        size_t spare_len = 0;
    };

    // A block of `rsz` bytes on `ralign` out of [base, base + total), or nullptr, the arena then
    // unchanged. The kept range takes it when it fits; else it is bumped, and the run-up it
    // leaves replaces the kept range only when strictly larger. Taking from the kept range keeps
    // the larger of the two pieces, the upper one on a tie. A bumped block that would run across
    // `line` (0: none) starts at the line instead. Caller serialises.
    //
    // The kept range never runs across the line only because the line sits on every block's
    // alignment, which the composition tool requires of a chip's `bank_line`.
    inline void* ram_arena_alloc(RamArena& a, uintptr_t base, size_t total, size_t rsz,
                                 size_t ralign, uintptr_t line = 0)
    {
        uintptr_t const mask = ~static_cast<uintptr_t>(ralign - 1);
        if (a.gap_len != 0)
        {
            uintptr_t const lo = base + a.gap_off;
            uintptr_t const hi = lo + a.gap_len;
            uintptr_t const at = (lo + (ralign - 1)) & mask;
            if (at >= lo and at <= hi and rsz <= hi - at)
            {
                size_t const before = static_cast<size_t>(at - lo);
                size_t const after = static_cast<size_t>(hi - at - rsz);
                if (after >= before)
                {
                    a.gap_off = static_cast<size_t>(at + rsz - base);
                    a.gap_len = after;
                }
                else
                {
                    a.gap_len = before;
                }
                return reinterpret_cast<void*>(at);
            }
        }
        uintptr_t const cur = base + a.used;
        uintptr_t at = (cur + (ralign - 1)) & mask;
        if (line != 0 and at < line and rsz > line - at)
        {
            at = (line + (ralign - 1)) & mask;
        }
        size_t const off = static_cast<size_t>(at - base);
        size_t const end = total - a.held;
        if (at < cur or off > end or rsz > end - off)
        {
            return nullptr;
        }
        size_t const run = static_cast<size_t>(at - cur);
        if (run > a.gap_len)
        {
            a.gap_off = a.used;
            a.gap_len = run;
        }
        a.used = off + rsz;
        return reinterpret_cast<void*>(at);
    }

    // `size` bytes on `align` from the kept piece of what was carved before when they fit it, the
    // larger rest of it then kept, the lower one on a tie; else below all of it. Or nullptr, the
    // arena then unchanged. They never run across `line`: they end at it instead. Caller serialises.
    //
    // A range from the kept piece is not checked against the line. It holds because a chip with a
    // `bank_line` has granule regions, where the only piece kept starts at the line; the kept piece
    // of power-of-two regions can span it.
    inline void* ram_arena_carve(RamArena& a, uintptr_t base, size_t total, size_t size,
                                 size_t align, uintptr_t line = 0)
    {
        uintptr_t const mask = ~static_cast<uintptr_t>(align - 1);
        if (size <= a.spare_len)
        {
            uintptr_t const lo = base + a.spare_off;
            uintptr_t const hi = lo + a.spare_len;
            uintptr_t const in = (hi - size) & mask;
            if (in >= lo)
            {
                size_t const below = static_cast<size_t>(in - lo);
                size_t const above = static_cast<size_t>(hi - in - size);
                a.spare_len = below;
                if (above > below)
                {
                    a.spare_off = static_cast<size_t>(in + size - base);
                    a.spare_len = above;
                }
                return reinterpret_cast<void*>(in);
            }
        }
        uintptr_t const floor = base + a.used;
        uintptr_t const top = base + (total - a.held);
        if (size > top - floor)
        {
            return nullptr;
        }
        uintptr_t at = (top - size) & mask;
        uintptr_t skipped = at + size;
        if (at >= floor and at < line and size > line - at)
        {
            if (size > line - floor)
            {
                return nullptr;
            }
            at = (line - size) & mask;
            skipped = line;
        }
        if (at < floor)
        {
            return nullptr;
        }
        if (top - skipped > a.spare_len)
        {
            a.spare_off = static_cast<size_t>(skipped - base);
            a.spare_len = static_cast<size_t>(top - skipped);
        }
        a.held = static_cast<size_t>(base + total - at);
        return reinterpret_cast<void*>(at);
    }
}

#endif
