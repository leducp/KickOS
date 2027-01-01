// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The DMA memory of each device the composition gives some (its `dma`): one block per device
// window, set aside at boot for the life of the system. It is the device's and no task's, so no
// budget pays for it and no death gives it back: a device its dead driver left running writes to
// its own block alone.

#ifndef KICKOS_DMA_H
#define KICKOS_DMA_H

#include <stddef.h>
#include <stdint.h>

#include <kickos/arch/arch.h>
#include <kickos/chip_limits.h>
#include <kickos/config.h>
#include <kickos/instance_local.h>
#include <kickos/sys/abi.h> // kos_thread_t, KOS_THREAD_NONE

// Whether a task of this build may hold a device that reads or writes memory by itself.
#ifndef KICKOS_HAVE_DMA
#define KICKOS_HAVE_DMA KICKOS_CHIP_BUS_MASTERS
#endif

namespace kickos
{
    // One device window and the bytes of its block, whole regions or whole pages, as the composition
    // tool rounded them.
    struct DmaRow
    {
        uintptr_t base;
        uint32_t window;
        uint32_t bytes;
    };

    // Where a row's block is. All zero until the boot seats it.
    struct DmaBlock
    {
#if KICKOS_HAVE_ASPACE
        // A frame run the kernel holds a reference on for good; each mapping holds one more.
        int run = 0;
#else
        uintptr_t at = 0;
        // The task last given the block, as dma_task_key answers it.
        uint32_t last = 0;
#endif
        // The thread clearing the block for its task, KOS_THREAD_NONE for none. It counts
        // only while that thread is not dying: no exit takes it back.
        kos_thread_t clearing = KOS_THREAD_NONE;
    };

    // Largest block first. Instance i's blocks start at blocks + i * count.
    struct DmaTable
    {
        DmaRow const* rows;
        DmaBlock* blocks;
        int count;
    };

#if KICKOS_HAVE_DMA
    // Defined by the system's generated pools TU (<kickos/pool_storage.h>).
    extern "C" DmaTable const kickos_dma_table;

    // The row of the device window [base, base + window), or -1.
    int dma_row_of(uintptr_t base, size_t window);

    inline DmaBlock& dma_block(int row)
    {
        return kickos_dma_table.blocks[static_cast<int>(kickos_instance_index()) * kickos_dma_table.count
                                       + row];
    }

#if KICKOS_HAVE_ASPACE
    // Every block's frames, out of a pool nothing else has taken from. False where they do not fit.
    // Boot, once.
    bool dma_blocks_seat();
#else
    // The alignment of a block of `bytes`: a region's, and at least the smaller of a page of 4096
    // and `bytes` rounded up to a power of two. tools/compose/kickos_compose/region.py dma_align.
    inline size_t dma_block_align(size_t bytes)
    {
        size_t align = arch_mpu_min_region();
        if (align == 0)
        {
            align = 16u;
        }
        if (arch_mpu_min_region() != 0 and arch_mpu_region_pow2() != 0)
        {
            align = bytes;
        }
        size_t natural = 1;
        while (natural < bytes and natural < 4096u)
        {
            natural = natural << 1;
        }
        if (natural > align)
        {
            return natural;
        }
        return align;
    }

    // Carves every block whose alignment is `align` off the arena (ram_ranges_carve). False where
    // one does not fit. Boot, once per alignment.
    bool dma_blocks_carve(size_t align);
#endif
#endif
}

// The bytes the frame pool must hold where the board translates (arch/common/frame_pool.ld.h).
#if KICKOS_HAVE_ASPACE
#define KICKOS_DMA_STR_(x) #x
#define KICKOS_DMA_STR(x) KICKOS_DMA_STR_(x)
#define KICKOS_SYSTEM_POOL_FRAMES(bytes)                                                           \
    __asm__(".globl " KICKOS_DMA_STR(__USER_LABEL_PREFIX__) "kickos_pool_frames\n"                 \
            ".set " KICKOS_DMA_STR(__USER_LABEL_PREFIX__) "kickos_pool_frames, " #bytes "\n");
#else
#define KICKOS_SYSTEM_POOL_FRAMES(bytes)
#endif

#if KICKOS_HAVE_DMA
// The blocks of one system in the TU of its pools: the frame pool's bytes, then a DmaRow per device, as
// the composer emitted them.
#define KICKOS_SYSTEM_DMA(frames, ...)                                                             \
    KICKOS_SYSTEM_POOL_FRAMES(frames)                                                              \
    namespace kickos                                                                               \
    {                                                                                              \
        namespace                                                                                  \
        {                                                                                          \
            constexpr DmaRow system_dma_rows[] = {__VA_ARGS__};                                    \
            constexpr int SYSTEM_DMA_ROWS = sizeof(system_dma_rows) / sizeof(system_dma_rows[0]);  \
            constinit DmaBlock system_dma_blocks[KICKOS_MAX_INSTANCES * SYSTEM_DMA_ROWS] = {};     \
        }                                                                                          \
        constinit DmaTable const kickos_dma_table = {system_dma_rows, system_dma_blocks,           \
                                                     SYSTEM_DMA_ROWS};                             \
    }
#define KICKOS_SYSTEM_NO_DMA()                                                                     \
    KICKOS_SYSTEM_POOL_FRAMES(0)                                                                   \
    namespace kickos                                                                               \
    {                                                                                              \
        constinit DmaTable const kickos_dma_table = {nullptr, nullptr, 0};                         \
    }
#else
#define KICKOS_SYSTEM_NO_DMA() KICKOS_SYSTEM_POOL_FRAMES(0)
#endif

#endif
