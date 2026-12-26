// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The range each declaration has of the arena, over the REAL kernel/mem/ramown.cc and the real
// arena rule: where the boot carves it, that blocks whose sizes add up to it fit whatever their
// order where a region is a power of two, and that a reset gives all of it back.

#include "../common/seam_pools.h"

#include "ram_arena.h"
#include "region_seam.h"

#include <kickos/budget.h>
#include <kickos/config.h>
#include <kickos/image.h>
#include <kickos/ramown.h>
#include <kickos/task.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <vector>

namespace
{
    constexpr uintptr_t ARENA_BASE = 0x20000140u;
    constexpr size_t ARENA_SIZE = 0x3FEC0u;
    constexpr size_t DECLS = 4;

    kickos::RamArena g_arena;
    kickos::Task g_tasks[DECLS];
    uint16_t g_heads[DECLS];
    uintptr_t g_bases[DECLS];
    uint32_t g_bytes[DECLS];

    size_t index_of(kickos::Task const* t)
    {
        return static_cast<size_t>(t - g_tasks);
    }
}

RegionSeam g_region_seam = {.ram_base = ARENA_BASE, .ram_size = ARENA_SIZE, .pow2 = 1};

extern "C"
{
    void* arch_ram_alloc(size_t size)
    {
        return kickos::ram_arena_alloc(g_arena, ARENA_BASE, ARENA_SIZE, arch_ram_region_size(size),
                                       arch_ram_region_align(size));
    }

    void* arch_ram_carve(size_t size, size_t align)
    {
        return kickos::ram_arena_carve(g_arena, ARENA_BASE, ARENA_SIZE, size, align);
    }
}

namespace kickos
{
    size_t image_decl_count()
    {
        return DECLS;
    }

    Task* task_decl_record(size_t decl)
    {
        return &g_tasks[decl];
    }

    int task_decl_of(Task const* t)
    {
        return static_cast<int>(index_of(t));
    }

    uint32_t task_budget(Task const* t, BudgetKind)
    {
        return g_bytes[index_of(t)];
    }

    uint16_t* task_ram_head(Task const* t)
    {
        return &g_heads[index_of(t)];
    }

    uintptr_t* task_ram_base(Task const* t)
    {
        return &g_bases[index_of(t)];
    }

    // The range is the bound here: nothing else refuses a block.
    bool task_admit(Task const*, BudgetKind, uint32_t)
    {
        return true;
    }
}

namespace
{
    class TaskRange : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            for (size_t i = 0; i < DECLS; i++)
            {
                kickos::ram_range_reset(&g_tasks[i]);
                g_bases[i] = 0;
                g_bytes[i] = 0;
            }
            g_arena = kickos::RamArena{};
            g_region_seam.min_region = 32u;
            g_region_seam.pow2 = 1;
        }

        static uintptr_t take(size_t decl, size_t size)
        {
            return reinterpret_cast<uintptr_t>(kickos::ram_owner_alloc(&g_tasks[decl], size));
        }
    };

    TEST_F(TaskRange, TheRangesStartOnTheLargestPowerOfTwoTheyHoldTheLargestAlignmentFirst)
    {
        g_bytes[0] = 0x100;
        g_bytes[1] = 0x6000;
        g_bytes[2] = 0x4010;
        ASSERT_TRUE(kickos::ram_ranges_carve());
        EXPECT_EQ(g_bases[1], 0x20038000u);
        EXPECT_EQ(g_bases[2], 0x20034000u) << "0x4010 is cut to whole units of a region";
        EXPECT_EQ(g_bases[0], 0x2003FF00u) << "what the first one skipped takes a later one";
        EXPECT_EQ(g_bases[3], 0u) << "a task that states nothing has no range";
        EXPECT_EQ(take(3, 32), 0u);
    }

    TEST_F(TaskRange, RangesTheArenaDoesNotHoldAreRefused)
    {
        g_bytes[0] = 0x20000;
        g_bytes[1] = 0x20000;
        EXPECT_FALSE(kickos::ram_ranges_carve());
    }

    // What makes a budget a promise where a region is a power of two: any blocks whose sizes add
    // up to it fit, in the order the task asks for them.
    TEST_F(TaskRange, PowerOfTwoBlocksThatAddUpToTheRangeFitInAnyOrder)
    {
        std::mt19937 rng(0x6A9);
        for (int round = 0; round < 400; round++)
        {
            SetUp();
            std::vector<size_t> blocks;
            size_t total = 0;
            while (blocks.size() < 7u and total < 0x8000u)
            {
                size_t const size = size_t{32} << (rng() % 9u);
                blocks.push_back(size);
                total += size;
            }
            g_bytes[0] = static_cast<uint32_t>(total);
            ASSERT_TRUE(kickos::ram_ranges_carve());
            std::shuffle(blocks.begin(), blocks.end(), rng);
            std::vector<std::pair<uintptr_t, size_t>> got;
            for (size_t const size : blocks)
            {
                uintptr_t const at = take(0, size);
                ASSERT_NE(at, 0u) << "round " << round << ", a block of " << size << " in " << total;
                EXPECT_EQ(at % size, 0u);
                EXPECT_GE(at, g_bases[0]);
                EXPECT_LE(at + size, g_bases[0] + total);
                for (auto const& [other, bytes] : got)
                {
                    EXPECT_TRUE(at + size <= other or other + bytes <= at) << "two blocks overlap";
                }
                got.emplace_back(at, size);
            }
            EXPECT_EQ(take(0, 32), 0u) << "a block past the range";
        }
    }

    TEST_F(TaskRange, AResetGivesTheWholeRangeAndItsRecordsBackAndNoOther)
    {
        g_bytes[0] = 0x400;
        g_bytes[1] = 0x400;
        ASSERT_TRUE(kickos::ram_ranges_carve());
        uintptr_t const kept = take(1, 0x400);
        ASSERT_NE(kept, 0u);
        kickos::ram_owner_open(&g_tasks[1], reinterpret_cast<void*>(kept));
        for (int life = 0; life < 3 * KICKOS_SEAM_RAM_OWNERS; life++)
        {
            uintptr_t const at = take(0, 0x200);
            ASSERT_NE(at, 0u) << "life " << life;
            EXPECT_EQ(at, g_bases[0] + 0x200u) << "the range moved";
            ASSERT_NE(take(0, 0x200), 0u);
            EXPECT_EQ(take(0, 32), 0u);
            kickos::ram_range_reset(&g_tasks[0]);
        }
        EXPECT_TRUE(kickos::ram_owner_nameable(&g_tasks[1], kept, 0x400));
        EXPECT_EQ(take(1, 32), 0u) << "the other task's range was reset with it";
    }

    TEST_F(TaskRange, BlocksOfAGranuleFillTheRangeToTheByte)
    {
        g_region_seam.pow2 = 0;
        g_bytes[0] = 0x3E0;
        ASSERT_TRUE(kickos::ram_ranges_carve());
        EXPECT_NE(take(0, 0x2C0), 0u);
        EXPECT_NE(take(0, 0x60), 0u);
        EXPECT_NE(take(0, 0xC0), 0u);
        EXPECT_EQ(take(0, 1), 0u);
    }
}
