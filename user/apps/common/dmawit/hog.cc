// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Takes every free frame of the machine, writes a pattern over them, waits past the device's period
// and reads them again: a frame of a dead driver that went back to the pool is among them.

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <stdint.h>

#include "report.h"

namespace
{
    constexpr size_t PAGE = 4096u;
    constexpr size_t LARGEST = 32u << 20;
    constexpr uint32_t BLOCKS = 64u;

    struct Block
    {
        volatile uint64_t* at;
        size_t words;
    };
    Block g_blocks[BLOCKS];

    uint64_t pattern(volatile uint64_t const* at)
    {
        return ~static_cast<uint64_t>(reinterpret_cast<uintptr_t>(at));
    }
}

int main(int, char**)
{
    kos_window w = {};
    if (kos_window_get(0u, &w) != 0)
    {
        return 2;
    }
    dmawit::Report* const report = dmawit::report_of(reinterpret_cast<void*>(w.base));

    uint32_t n = 0;
    for (size_t size = LARGEST; size >= PAGE; size = size / 2u)
    {
        while (n < BLOCKS)
        {
            void* const p = kos_ram_alloc(size);
            if (p == nullptr)
            {
                break;
            }
            // The last frames may go to the page tables of a grant, or leave none for them.
            if (kos_mem_self_grant(p, size, 0) != 0)
            {
                break;
            }
            g_blocks[n].at = static_cast<volatile uint64_t*>(p);
            g_blocks[n].words = size / sizeof(uint64_t);
            report->held = report->held + static_cast<uint32_t>(size / PAGE);
            n++;
        }
    }
    for (uint32_t k = 0; k < n; k++)
    {
        for (size_t i = 0; i < g_blocks[k].words; i++)
        {
            g_blocks[k].at[i] = pattern(&g_blocks[k].at[i]);
        }
    }
    report->filled_ns = kos_monotonic_now().ns;
    report->rc = kos_mem_count(KOS_MEM_FRAMES_FREE, &report->free);

    kos::sleep_for(std::chrono::nanoseconds{dmawit::PERIOD_NS} + std::chrono::seconds{1});
    for (uint32_t k = 0; k < n; k++)
    {
        for (size_t i = 0; i < g_blocks[k].words; i++)
        {
            if (g_blocks[k].at[i] != pattern(&g_blocks[k].at[i]))
            {
                report->broken = report->broken + 1u;
            }
        }
    }
    dmawit::finish(report);
    while (true)
    {
        kos::sleep_for(std::chrono::seconds{60});
    }
}
