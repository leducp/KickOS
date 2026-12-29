/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * The frame pool a translating chip's script carves holds what the system's boot is sure to take: the
 * devices' DMA blocks, then the init's blocks and the declared threads' stacks. The figure is the absolute
 * symbol kickos_pool_frames, 0 with no DMA memory, which the system's pools TU defines (<kickos/dma.h>). It is
 * asserted in the kernel's own link: the composition's asserts.ld reaches the images' links alone here,
 * and none of them holds the pool.
 */

#ifndef KICKOS_ARCH_COMMON_FRAME_POOL_LD_H
#define KICKOS_ARCH_COMMON_FRAME_POOL_LD_H

/* The allocator's record at the end of the pool: a byte per frame of 4096, and a word per order, in whole
 * frames (kernel/mem/frame.cc, init). */
#define KICKOS_FRAME_POOL_RECORD                                                                   \
    ALIGN((__kickos_frame_pool_end - __kickos_frame_pool_start) / 4096 + 512, 4096)

#define KICKOS_FRAME_POOL_ASSERT()                                                                 \
    ASSERT(__kickos_frame_pool_end - __kickos_frame_pool_start                                     \
               >= kickos_pool_frames + KICKOS_FRAME_POOL_RECORD,                                   \
           "KickOS: the frame pool cannot hold the devices' DMA memory, the composition's `dma`, beside the init's blocks and the declared stacks (kickos_pool_frames bytes in all)")

#endif
