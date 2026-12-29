// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/dma.h>

#if KICKOS_HAVE_DMA

#include <kickos/frame_pool.h>
#include <kickos/irqlock.h>

namespace kickos
{
    int dma_row_of(uintptr_t base, size_t window)
    {
        for (int i = 0; i < kickos_dma_table.count; i++)
        {
            DmaRow const& row = kickos_dma_table.rows[i];
            if (row.base == base and row.window == window)
            {
                return i;
            }
        }
        return -1;
    }

#if KICKOS_HAVE_ASPACE
    bool dma_blocks_seat()
    {
        size_t const g = arch_aspace_granule();
        for (int i = 0; i < kickos_dma_table.count; i++)
        {
            size_t const pages = kickos_dma_table.rows[i].bytes / g;
            arch_phys_addr_t const frames = frame_pool_alloc_last(pages);
            if (frames == 0)
            {
                return false;
            }
            IrqLock lock;
            int const run = frame_run_create_empty(nullptr);
            if (not frame_run_fill(run, frames, static_cast<uint32_t>(pages)))
            {
                return false;
            }
            dma_block(i).run = run;
        }
        return true;
    }
#else
    bool dma_blocks_carve(size_t align)
    {
        for (int i = 0; i < kickos_dma_table.count; i++)
        {
            DmaRow const& row = kickos_dma_table.rows[i];
            size_t const bytes = row.bytes;
            if (dma_block_align(bytes) != align)
            {
                continue;
            }
            void* const at = arch_ram_carve(bytes, align);
            if (at == nullptr)
            {
                return false;
            }
            dma_block(i).at = reinterpret_cast<uintptr_t>(at);
            arch_dma_confine(row.base, dma_block(i).at, bytes);
        }
        return true;
    }
#endif
}

#endif
