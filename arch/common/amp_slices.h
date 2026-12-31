// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Where every node's slice of an own-image AMP partition is, for the C++ of the node that starts
// the others or shuts them out. The addresses are the ones amp_partition.ld.h links by.

#ifndef KICKOS_ARCH_COMMON_AMP_SLICES_H
#define KICKOS_ARCH_COMMON_AMP_SLICES_H

#include <amp_partition.ld.h>

#include <stdint.h>

namespace kickos::amp_slices
{
    constexpr uintptr_t SIZE[KICKOS_AMP_NODES] = {KICKOS_AMP_SLICE_LIST};

    // The sum of the slices below `node`, in the form a uniform list folds to node * SIZE[0].
    constexpr uintptr_t offset(uint32_t node)
    {
        uintptr_t sum = static_cast<uintptr_t>(node) * SIZE[0];
        for (uint32_t k = 1; k < KICKOS_AMP_NODES; k++)
        {
            if (k < node)
            {
                sum += SIZE[k] - SIZE[0];
            }
        }
        return sum;
    }
    static_assert(offset(KICKOS_AMP_NODE_ID) == KICKOS_AMP_IMAGE_OFFSET
                      and offset(KICKOS_AMP_NODES) == KICKOS_AMP_SLICES_SIZE,
                  "the slice list and the geometry this image is linked at disagree");

    // Physical, and the node's entry.
    constexpr uintptr_t base(uint32_t node)
    {
        return static_cast<uintptr_t>(KICKOS_AMP_PARTITION_BASE) + offset(node);
    }
}

#endif
