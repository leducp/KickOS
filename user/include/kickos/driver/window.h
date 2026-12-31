// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a class engine opened by window reads of the window it was handed. It compiles as C.

#ifndef KICKOS_DRIVER_WINDOW_H
#define KICKOS_DRIVER_WINDOW_H

#include <kickos/sys.h>
#include <kickos/sys/abi.h>
#include <kickos/sys/table.h> // KOS_TABLE_NONE

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    // Where the calling task reaches the device window at place `window` of its window list,
    // for an engine whose register block is `extent` bytes: 0 for a place that holds no device
    // window, or one shorter than the block.
    static inline uintptr_t kos_device_block_regs(uint32_t window, uint32_t extent)
    {
        struct kos_window at;
        if (kos_window_get(window, &at) != 0)
        {
            return 0u;
        }
        if (at.kind != KOS_WINDOW_DEVICE or at.size < extent)
        {
            return 0u;
        }
        return (uintptr_t)at.address;
    }

    // kos_device_block_regs for an engine that states no extent.
    static inline uintptr_t kos_device_window_regs(uint32_t window)
    {
        return kos_device_block_regs(window, 0u);
    }

    // The place, in the calling task's window list, of the device window that starts at `base`, or
    // KOS_TABLE_NONE.
    static inline uint32_t kos_device_window_at(uintptr_t base)
    {
        struct kos_window held;
        for (uint32_t k = 0u; k < KOS_WINDOW_PLACES; k++)
        {
            // A place given back leaves a hole below the others.
            if (kos_window_get(k, &held) == 0 and held.kind == KOS_WINDOW_DEVICE
                and (uintptr_t)held.address == base)
            {
                return k;
            }
        }
        return KOS_TABLE_NONE;
    }

#ifdef __cplusplus
}
#endif

#endif
