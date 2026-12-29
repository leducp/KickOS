// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The devices' DMA blocks and the tasks' ranges as the boot carves them, over the REAL
// kernel/mem/ramown.cc, kernel/mem/dma.cc and the real arena rule, against where the composition
// tool places the same sets (emit_carve.py).

#include "ram_arena.h"
#include "region_seam.h"

#include <kickos/budget.h>
#include <kickos/dma.h>
#include <kickos/image.h>
#include <kickos/ramown.h>
#include <kickos/task.h>

#include <gtest/gtest.h>

#include "carve_table.h"

#include <vector>

namespace
{
    kickos::RamArena g_arena;
    kickos::Task g_tasks[CARVE_TASKS];
    uint16_t g_heads[CARVE_TASKS];
    uintptr_t g_bases[CARVE_TASKS];
    uint32_t g_budgets[CARVE_TASKS];
    kickos::DmaRow g_rows[CARVE_BLOCKS];
    kickos::DmaBlock g_blocks[CARVE_BLOCKS];

    struct Confined
    {
        uintptr_t device;
        uintptr_t base;
        size_t size;
    };
    std::vector<Confined> g_confined; // what the chip was asked to hold, in order
}

RegionSeam g_region_seam = {.ram_base = CARVE_BASE, .ram_size = CARVE_SIZE, .pow2 = 1};

extern "C"
{
    void* arch_ram_alloc(size_t size)
    {
        return kickos::ram_arena_alloc(g_arena, CARVE_BASE, CARVE_SIZE, arch_ram_region_size(size),
                                       arch_ram_region_align(size));
    }

    void arch_dma_confine(uintptr_t device, uintptr_t base, size_t size)
    {
        g_confined.push_back({device, base, size});
    }

    void* arch_ram_carve(size_t size, size_t align)
    {
        return kickos::ram_arena_carve(g_arena, CARVE_BASE, CARVE_SIZE, size, align);
    }
}

namespace kickos
{
    DmaTable const kickos_dma_table = {g_rows, g_blocks, CARVE_BLOCKS};

    size_t image_decl_count()
    {
        return CARVE_TASKS;
    }

    Task* task_decl_record(size_t decl)
    {
        return &g_tasks[decl];
    }

    int task_decl_of(Task const* t)
    {
        return static_cast<int>(t - g_tasks);
    }

    uint32_t task_budget(Task const* t, BudgetKind)
    {
        return g_budgets[t - g_tasks];
    }

    uint16_t* task_ram_head(Task const* t)
    {
        return &g_heads[t - g_tasks];
    }

    uintptr_t* task_ram_base(Task const* t)
    {
        return &g_bases[t - g_tasks];
    }

    bool task_admit(Task const*, BudgetKind, uint32_t)
    {
        return true;
    }
}

TEST(DmaCarve, TheBootPlacesEverySetWhereTheCompositionToolDoes)
{
    int fitted = 0;
    int refused = 0;
    for (CarveSet const& set : CARVE_SETS)
    {
        g_arena = kickos::RamArena{};
        g_confined.clear();
        g_region_seam.min_region = 32u;
        g_region_seam.pow2 = set.pow2;
        for (int i = 0; i < CARVE_TASKS; i++)
        {
            g_bases[i] = 0;
            g_budgets[i] = set.budget[i];
        }
        for (int i = 0; i < CARVE_BLOCKS; i++)
        {
            g_rows[i] = {0x40000000u + 0x1000u * static_cast<uint32_t>(i), 0x1000u, set.bytes[i]};
            g_blocks[i] = {};
        }
        ASSERT_EQ(kickos::ram_ranges_carve(), set.fits);
        if (not set.fits)
        {
            refused++;
            continue;
        }
        fitted++;
        for (int i = 0; i < CARVE_TASKS; i++)
        {
            EXPECT_EQ(g_bases[i], set.range[i]) << "task " << i;
        }
        for (int i = 0; i < CARVE_BLOCKS; i++)
        {
            EXPECT_EQ(g_blocks[i].at, set.block[i]) << "block " << i;
            EXPECT_TRUE(arch_ram_region_admissible(g_blocks[i].at, set.bytes[i])) << "block " << i;
        }
        // Each device is held to its own block, once.
        ASSERT_EQ(g_confined.size(), static_cast<size_t>(CARVE_BLOCKS));
        for (Confined const& c : g_confined)
        {
            size_t const i = (c.device - 0x40000000u) / 0x1000u;
            ASSERT_LT(i, static_cast<size_t>(CARVE_BLOCKS));
            EXPECT_EQ(c.device, g_rows[i].base);
            EXPECT_EQ(c.base, set.block[i]) << "block " << i;
            EXPECT_EQ(c.size, set.bytes[i]) << "block " << i;
        }
    }
    EXPECT_GT(fitted, 0);
    EXPECT_GT(refused, 0);
}
