// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a class engine opened by window reads of the window it was handed. It compiles as C.

#ifndef KICKOS_DRIVER_WINDOW_H
#define KICKOS_DRIVER_WINDOW_H

#include <kickos/sys.h>
#include <kickos/sys/abi.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    // Where the calling thread reaches the device window at place `window` of its spawn list,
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
        return at.base;
    }

    // kos_device_block_regs for an engine that states no extent.
    static inline uintptr_t kos_device_window_regs(uint32_t window)
    {
        return kos_device_block_regs(window, 0u);
    }

#ifdef __cplusplus
}
#endif

#endif
