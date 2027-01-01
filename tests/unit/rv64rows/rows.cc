// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the rows of an AMP node open to a device window (arch/riscv/rv64imac/node_rows.h), over the rows
// the host tool writes for the emulated RV64 pair where node 1's composition names the RTC: node 1 as it is
// by default, and closed to every device but its own.

#include "arch/riscv/rv64imac/node_rows.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    using kickos::rv64::node_rows_open;

    constexpr uint8_t RW = KICKOS_GATE_R | KICKOS_GATE_W;
    constexpr uint8_t RWX = RW | KICKOS_GATE_X;

    constexpr kickos_gate_row FIRST[] = {
        {0x83C00000u, 0x400000u, 0, 0, 0, RW, 0},
        {0x82000000u, 0x1C00000u, 0, 0, 0, 0, 0},
        {0x00101000u, 0x1000u, 0, 0, 0, 0, 0},
    };
    constexpr kickos_gate_row SECOND[] = {
        {0x83C00000u, 0x400000u, 0, 0, 1, RW, 0},
        {0x82000000u, 0x1C00000u, 0, 0, 1, RWX, 0},
        {0x10000000u, 0x1000u, 0, 0, 1, 0, 0}, // node 0's console
        {0x00000000u, 0x80000000u, 0, 0, 1, RW, 0},
    };
    constexpr kickos_gate_row CLOSED[] = {
        {0x83C00000u, 0x400000u, 0, 0, 1, RW, 0},
        {0x82000000u, 0x1C00000u, 0, 0, 1, RWX, 0},
        {0x00100000u, 0x2000u, 0, 0, 1, RW, 0}, // the finisher and the RTC touch
        {0x02000000u, 0x10000u, 0, 0, 1, RW, 0},
    };

    bool first(uint64_t base, uint64_t size)
    {
        return node_rows_open(FIRST, sizeof(FIRST) / sizeof(FIRST[0]), 0u, base, size);
    }

    bool second(uint64_t base, uint64_t size)
    {
        return node_rows_open(SECOND, sizeof(SECOND) / sizeof(SECOND[0]), 1u, base, size);
    }

    bool closed(uint64_t base, uint64_t size)
    {
        return node_rows_open(CLOSED, sizeof(CLOSED) / sizeof(CLOSED[0]), 1u, base, size);
    }
}

TEST(Rv64Rows, the_node_that_names_a_device_has_it_and_node_0_does_not)
{
    EXPECT_TRUE(second(0x00101000u, 0x1000u));
    EXPECT_TRUE(closed(0x00101000u, 0x1000u));
    EXPECT_FALSE(first(0x00101000u, 0x1000u));
    EXPECT_TRUE(first(0x10000000u, 0x1000u));
    EXPECT_FALSE(second(0x10000000u, 0x1000u));
    EXPECT_FALSE(closed(0x10000000u, 0x1000u));
}

TEST(Rv64Rows, a_device_no_node_names_is_closed_to_a_closed_node_alone)
{
    EXPECT_TRUE(first(0x10001000u, 0x8000u));
    EXPECT_TRUE(second(0x10001000u, 0x8000u));
    EXPECT_FALSE(closed(0x10001000u, 0x1000u));
}

TEST(Rv64Rows, a_window_a_row_holds_in_part_is_refused_whole)
{
    EXPECT_FALSE(closed(0x00101000u, 0x2000u));
    EXPECT_FALSE(closed(0x000FF000u, 0x2000u));
    EXPECT_FALSE(closed(0x000FF000u, 0x4000u));
    EXPECT_FALSE(second(0x0FFFF000u, 0x2000u));
    EXPECT_FALSE(second(0x7FFFF000u, 0x2000u));
    EXPECT_FALSE(first(0x00100000u, 0x2000u));
    EXPECT_FALSE(first(0x00101000u, 0x2000u));
    EXPECT_FALSE(first(0x00100000u, 0x3000u));
    EXPECT_TRUE(first(0x00102000u, 0x1000u));
    EXPECT_TRUE(first(0x00100000u, 0x1000u));
}

TEST(Rv64Rows, a_size_that_wraps_is_refused)
{
    EXPECT_FALSE(node_rows_open(&CLOSED[2], 1u, 1u, 0x00101000u, ~0ull));
    EXPECT_FALSE(first(0x00100000u, ~0ull));
}

TEST(Rv64Rows, a_row_of_another_node_opens_nothing)
{
    EXPECT_FALSE(node_rows_open(FIRST, 1u, 1u, 0x83C00000u, 0x1000u));
    EXPECT_FALSE(node_rows_open(nullptr, 0u, 1u, 0x10000000u, 0x1000u));
    EXPECT_TRUE(node_rows_open(nullptr, 0u, 0u, 0x10000000u, 0x1000u));
}

TEST(Rv64Rows, a_row_that_only_reads_opens_no_device_window)
{
    constexpr kickos_gate_row rows[] = {{0x00101000u, 0x1000u, 0, 0, 1, KICKOS_GATE_R, 0}};
    EXPECT_FALSE(node_rows_open(rows, 1u, 1u, 0x00101000u, 0x1000u));
}
