// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The PMP entries of an own-image AMP node on RV64 (arch/riscv/common/rv64_pmp.h), over a model of
// the check as the RISC-V Privileged ISA states it (20260120, section 3.7): the lowest-numbered
// entry that matches any byte of an access decides it and must match every byte; an entry that is not
// locked leaves machine mode alone; and where none matches, machine mode passes and supervisor mode
// does not.

#include "arch/riscv/common/rv64_pmp.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    namespace pmp = kickos::rv64::pmp;
    using pmp::Device;
    using pmp::EVERY_NODE;
    using pmp::Range;
    using pmp::Rows;

    enum class Mode
    {
        SUPERVISOR,
        MACHINE
    };

    uint8_t cfg_of(Rows const& rows, uint32_t i)
    {
        return static_cast<uint8_t>(rows.cfg >> (8u * i));
    }

    // The span entry `i` matches, or an empty one.
    Range span_of(Rows const& rows, uint32_t i)
    {
        uint8_t const how = cfg_of(rows, i) & pmp::NAPOT;
        if (how == pmp::TOR)
        {
            uint64_t lo = 0;
            if (i != 0u)
            {
                lo = rows.addr[i - 1u] << 2;
            }
            return {lo, (rows.addr[i] << 2) - lo};
        }
        if (how == pmp::NAPOT)
        {
            uint64_t const ones = static_cast<uint64_t>(__builtin_ctzll(~rows.addr[i]));
            uint64_t const size = 8ull << ones;
            return {(rows.addr[i] << 2) & ~(size - 1u), size};
        }
        return {0, 0};
    }

    bool passes(Rows const& rows, Mode mode, uint8_t access, uint64_t at, uint64_t bytes = 8u)
    {
        for (uint32_t i = 0; i < pmp::ENTRIES; i++)
        {
            Range const span = span_of(rows, i);
            if (span.size == 0u or at + bytes <= span.base or at >= span.end())
            {
                continue;
            }
            if (not span.within(at, at + bytes))
            {
                return false;
            }
            uint8_t const cfg = cfg_of(rows, i);
            if (mode == Mode::MACHINE and (cfg & pmp::LOCK) == 0u)
            {
                return true;
            }
            return (cfg & access) == access;
        }
        return mode == Mode::MACHINE;
    }

    void expect_all(Rows const& rows, uint64_t at, bool r, bool w, bool x)
    {
        for (Mode const mode : {Mode::SUPERVISOR, Mode::MACHINE})
        {
            EXPECT_EQ(passes(rows, mode, pmp::R, at), r) << std::hex << at << " read, mode " << static_cast<int>(mode);
            EXPECT_EQ(passes(rows, mode, pmp::W, at), w) << std::hex << at << " write, mode " << static_cast<int>(mode);
            EXPECT_EQ(passes(rows, mode, pmp::X, at), x) << std::hex << at << " fetch, mode " << static_cast<int>(mode);
        }
    }

    constexpr uint64_t MIB = 1ull << 20;

    // qemu-riscv64's pair: node 1's slice alone is no power of two.
    constexpr Range VIRT_SLICES[] = {{0x80000000u, 32u * MIB}, {0x82000000u, 28u * MIB}};
    constexpr Range VIRT_WINDOW = {0x83C00000u, 4u * MIB};
    constexpr Device VIRT_DEVICES[] = {
        {{0x02000000u, 0x10000u}, EVERY_NODE},
        {{0x0C000000u, 0x4000000u}, EVERY_NODE},
        {{0x00100000u, 0x1000u}, EVERY_NODE},
        {{0x10000000u, 0x1000u}, 0u},
        {{0x00101000u, 0x1000u}, EVERY_NODE},
        {{0x10001000u, 0x8000u}, EVERY_NODE},
    };

    // A CV1800B pair: node 1 with three device ranges of its own.
    constexpr Range DUO_SLICES[] = {{0x80000000u, 32u * MIB}, {0x82000000u, 30u * MIB}};
    constexpr Range DUO_WINDOW = {0x83E00000u, 2u * MIB};
    constexpr Device DUO_DEVICES[] = {
        {{0x01900000u, 0x1000u}, EVERY_NODE},
        {{0x70000000u, 0x8000000u}, EVERY_NODE},
        {{0x04010000u, 0x10000u}, 1u},
        {{0x03020000u, 0x1000u}, 1u},
        {{0x04150000u, 0x10000u}, 1u},
    };
    constexpr uint64_t DUO_RESET = 0x03003000u;
}

TEST(Rv64Pmp, a_node_reaches_its_slice_the_window_and_its_devices_and_nothing_else)
{
    constexpr Rows rows = pmp::rows_of(1u, VIRT_SLICES, VIRT_WINDOW, VIRT_DEVICES);
    ASSERT_TRUE(rows.fits);
    expect_all(rows, 0x82000000u, true, true, true);
    expect_all(rows, 0x83C00000u - 8u, true, true, true);
    expect_all(rows, 0x83C00000u, true, true, false);
    expect_all(rows, 0x84000000u - 8u, true, true, false);
    expect_all(rows, 0x0200BFF8u, true, true, false);
    expect_all(rows, 0x0C201004u, true, true, false);
    expect_all(rows, 0x00100000u, true, true, false);

    expect_all(rows, 0x80000000u, false, false, false);
    expect_all(rows, 0x82000000u - 8u, false, false, false);
    expect_all(rows, 0x84000000u, false, false, false);
    expect_all(rows, 0x00101FF8u, true, true, false);
    expect_all(rows, 0x10001000u, true, true, false);
    expect_all(rows, 0x10009000u - 8u, true, true, false);
    expect_all(rows, 0x10000000u, false, false, false);
    expect_all(rows, 0x10001000u - 8u, false, false, false);
    expect_all(rows, 0x10009000u, false, false, false);
    expect_all(rows, 0x00102000u, false, false, false);
    expect_all(rows, 0u, false, false, false);
    expect_all(rows, 0x400000000u, false, false, false);
}

TEST(Rv64Pmp, node_0_is_shut_out_of_the_peers_slice_and_of_nothing_more)
{
    constexpr Rows rows = pmp::rows_of(0u, VIRT_SLICES, VIRT_WINDOW, VIRT_DEVICES);
    ASSERT_TRUE(rows.fits);
    expect_all(rows, 0x80000000u, true, true, true);
    expect_all(rows, 0x82000000u - 8u, true, true, true);
    expect_all(rows, 0x82000000u, false, false, false);
    expect_all(rows, 0x83C00000u - 8u, false, false, false);
    expect_all(rows, 0x83C00000u, true, true, false);
    expect_all(rows, 0x84000000u, true, true, true);
    expect_all(rows, 0x0200BFF8u, true, true, true);
    expect_all(rows, 0x10000000u, true, true, true);
}

TEST(Rv64Pmp, a_devices_node_has_it_and_node_0_does_not)
{
    constexpr Rows first = pmp::rows_of(0u, DUO_SLICES, DUO_WINDOW, DUO_DEVICES);
    constexpr Rows second = pmp::rows_of(1u, DUO_SLICES, DUO_WINDOW, DUO_DEVICES);
    ASSERT_TRUE(first.fits);
    ASSERT_TRUE(second.fits);
    EXPECT_EQ(second.count, pmp::ENTRIES) << "three ranges of node 1's own fill what a C906 has";
    for (Device const& device : DUO_DEVICES)
    {
        bool const shared = device.node == EVERY_NODE;
        expect_all(first, device.range.base, shared, shared, shared);
        expect_all(second, device.range.base, true, true, false);
        expect_all(second, device.range.end() - 8u, true, true, false);
    }
    expect_all(first, DUO_RESET, true, true, true);
    expect_all(second, DUO_RESET, false, false, false);
    expect_all(first, 0x83E00000u, true, true, false);
    expect_all(second, 0x83E00000u - 8u, true, true, true);
}

// The two I2C controllers of a CV1800B, stated out of order and with another device between them.
TEST(Rv64Pmp, two_devices_that_touch_take_one_entry)
{
    constexpr Device apart[] = {
        {{0x04010000u, 0x10000u}, 1u}, {{0x01900000u, 0x1000u}, EVERY_NODE}, {{0x04030000u, 0x10000u}, 1u}};
    constexpr Device touching[] = {
        {{0x04010000u, 0x10000u}, 1u}, {{0x01900000u, 0x1000u}, EVERY_NODE}, {{0x04000000u, 0x10000u}, 1u}};
    for (uint32_t self = 0; self < 2u; self++)
    {
        Rows const rows = pmp::rows_of(self, DUO_SLICES, DUO_WINDOW, touching);
        EXPECT_EQ(rows.count + 1u, pmp::rows_of(self, DUO_SLICES, DUO_WINDOW, apart).count);
        for (uint64_t const at : {0x04000000u, 0x0400FFF8u, 0x04010000u, 0x0401FFF8u})
        {
            expect_all(rows, at, self == 1u, self == 1u, false);
        }
        expect_all(rows, 0x04020000u, self == 0u, self == 0u, self == 0u);
    }
}

TEST(Rv64Pmp, one_range_too_many_is_refused)
{
    constexpr Device devices[] = {
        DUO_DEVICES[0], DUO_DEVICES[1], DUO_DEVICES[2], DUO_DEVICES[3], DUO_DEVICES[4],
        {{0x04160000u, 0x10000u}, 1u},
    };
    constexpr Rows held = pmp::rows_of(1u, DUO_SLICES, DUO_WINDOW, devices);
    EXPECT_FALSE(held.fits);
    constexpr Rows open = pmp::rows_of(0u, DUO_SLICES, DUO_WINDOW, devices);
    EXPECT_TRUE(open.fits);
}

// Three nodes of 20 MiB: no slice is a block, and none but the last has the window beside it.
TEST(Rv64Pmp, a_slice_that_is_no_block_is_held_to_its_own_bytes)
{
    constexpr Range slices[] = {
        {0x80000000u, 20u * MIB}, {0x81400000u, 20u * MIB}, {0x82800000u, 20u * MIB}};
    constexpr Range window = {0x83C00000u, 2u * MIB};
    constexpr Device devices[] = {{{0x02000000u, 0x10000u}, EVERY_NODE}};
    for (uint32_t self = 0; self < 3u; self++)
    {
        Rows const rows = pmp::rows_of(self, slices, window, devices);
        ASSERT_TRUE(rows.fits);
        for (uint64_t at = 0x80000000u; at < 0x84000000u; at += MIB)
        {
            bool reach = self == 0u;
            bool run = self == 0u;
            for (uint32_t node = 0; node < 3u; node++)
            {
                if (at >= slices[node].base and at < slices[node].end())
                {
                    reach = node == self;
                    run = reach;
                }
            }
            if (at >= window.base and at < window.end())
            {
                reach = true;
                run = false;
            }
            expect_all(rows, at, reach, reach, run);
            expect_all(rows, at + MIB - 8u, reach, reach, run);
        }
    }
}

// An entry left open could be written again by the machine-mode code in the node's own memory.
TEST(Rv64Pmp, every_entry_that_refuses_or_bounds_is_locked)
{
    constexpr Range slices[] = {{0x80000000u, 20u * MIB}, {0x81400000u, 20u * MIB}};
    constexpr Range window = {0x82800000u, 2u * MIB};
    constexpr Device devices[] = {{{0x01900000u, 0x1000u}, EVERY_NODE}, {{0x04010000u, 0x10000u}, 1u}};
    for (uint32_t self = 0; self < 2u; self++)
    {
        Rows const rows = pmp::rows_of(self, slices, window, devices);
        ASSERT_TRUE(rows.fits);
        for (uint32_t i = 0; i < rows.count; i++)
        {
            bool const everything_open = self == 0u and i + 1u == rows.count;
            EXPECT_EQ((cfg_of(rows, i) & pmp::LOCK) != 0u, not everything_open) << "node " << self << " entry " << i;
        }
    }
}
