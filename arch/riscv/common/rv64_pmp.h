// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The PMP entries that hold one node of an own-image AMP partition, computed from the partition's
// data alone and seated by rv64_start.inc before the node's kernel runs. Register facts: RISC-V
// Privileged ISA 20260120, section 3.7.
//
// The lowest-numbered entry that matches any byte of an access decides it, so the order of the
// entries is part of what they say. A LOCKED entry also binds machine mode, until the hart resets:
// the node's own machine-mode code sits in memory its kernel writes.

#ifndef KICKOS_ARCH_RISCV_COMMON_RV64_PMP_H
#define KICKOS_ARCH_RISCV_COMMON_RV64_PMP_H

#include <stddef.h>
#include <stdint.h>

namespace kickos::rv64::pmp
{
    constexpr uint8_t R = 1u << 0;
    constexpr uint8_t W = 1u << 1;
    constexpr uint8_t X = 1u << 2;
    constexpr uint8_t TOR = 1u << 3;
    constexpr uint8_t NAPOT = 3u << 3;
    constexpr uint8_t LOCK = 1u << 7;

    // One pmpcfg register's, and all the entries a C906 has.
    constexpr uint32_t ENTRIES = 8;

    // Physical. A size of 0 names nothing.
    struct Range
    {
        uint64_t base;
        uint64_t size;

        constexpr uint64_t end(void) const
        {
            return base + size;
        }
        constexpr bool within(uint64_t lo, uint64_t hi) const
        {
            return lo == hi or (lo >= base and hi <= end());
        }
    };

    // A device every node reaches, or one only `node` does.
    constexpr uint32_t EVERY_NODE = ~0u;
    struct Device
    {
        Range range;
        uint32_t node;
    };

    // rv64_start.inc reads the registers' values by position: the configuration, then the addresses.
    struct Rows
    {
        uint64_t cfg = 0;
        uint64_t addr[ENTRIES] = {};
        uint32_t count = 0;
        // False where the entries ran out: the rows then hold nobody.
        bool fits = true;

        constexpr void push(uint8_t what, uint64_t at)
        {
            if (count == ENTRIES)
            {
                fits = false;
                return;
            }
            cfg |= static_cast<uint64_t>(what) << (8u * count);
            addr[count] = at;
            count++;
        }
    };
    static_assert(offsetof(Rows, cfg) == 0 and offsetof(Rows, addr) == 8 and ENTRIES == 8,
                  "rv64_start.inc loads the configuration at 0 and eight addresses from 8");

    // The smallest naturally aligned power of two, 8 bytes at least, that holds `range`.
    constexpr Range block_of(Range range)
    {
        uint64_t size = 8u;
        while ((range.base & ~(size - 1u)) + size < range.end())
        {
            size <<= 1;
        }
        return {range.base & ~(size - 1u), size};
    }

    // `ahead` is a range an earlier entry decides: a block that reaches past `range` into it alone
    // gives nothing away, and costs one entry where a pair would cost two.
    constexpr void hold(Rows& rows, Range range, uint8_t rights, Range ahead)
    {
        if (range.size == 0u)
        {
            return;
        }
        uint8_t const what = LOCK | rights;
        Range const block = block_of(range);
        if (ahead.within(block.base, range.base) and ahead.within(range.end(), block.end()))
        {
            rows.push(what | NAPOT, (block.base >> 2) | (block.size / 8u - 1u));
            return;
        }
        // The lower bound's own configuration is locked too: open, it could be made an entry that
        // comes first.
        rows.push(LOCK, range.base >> 2);
        rows.push(what | TOR, range.end() >> 2);
    }

    // The devices of `devices` that `wanted` picks, in address order: two that touch are one range.
    template <size_t DEVICES, typename Wanted>
    constexpr void hold_devices(Rows& rows, Device const (&devices)[DEVICES], uint8_t rights, Wanted wanted)
    {
        Range picked[DEVICES] = {};
        size_t count = 0;
        for (Device const& device : devices)
        {
            if (not wanted(device.node))
            {
                continue;
            }
            size_t at = count;
            while (at != 0u and picked[at - 1u].base > device.range.base)
            {
                picked[at] = picked[at - 1u];
                at--;
            }
            picked[at] = device.range;
            count++;
        }
        Range run = {};
        for (size_t i = 0; i < count; i++)
        {
            if (run.size != 0u and run.end() == picked[i].base)
            {
                run.size += picked[i].size;
                continue;
            }
            hold(rows, run, rights, {});
            run = picked[i];
        }
        hold(rows, run, rights, {});
    }

    // The whole address space: every address bit the register has.
    constexpr uint64_t EVERYTHING = ~0ull >> 10;

    // Node 0 starts the others and holds what they lack, so its rows shut out each peer's slice and
    // devices and leave the rest open. Any other node's list what it may touch, and end with nothing.
    template <size_t NODES, size_t DEVICES>
    constexpr Rows rows_of(uint32_t self, Range const (&slices)[NODES], Range window,
                           Device const (&devices)[DEVICES])
    {
        Rows rows;
        hold(rows, window, R | W, {});
        if (self == 0u)
        {
            for (size_t node = 1; node < NODES; node++)
            {
                hold(rows, slices[node], 0u, window);
            }
            hold_devices(rows, devices, 0u, [](uint32_t node) { return node != EVERY_NODE and node != 0u; });
            rows.push(NAPOT | R | W | X, EVERYTHING);
            return rows;
        }
        hold(rows, slices[self], R | W | X, window);
        hold_devices(rows, devices, R | W, [self](uint32_t node) { return node == EVERY_NODE or node == self; });
        rows.push(LOCK | NAPOT, EVERYTHING);
        return rows;
    }
}

#endif
