// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// arch_window_gate_open on a node of an own-image AMP partition: what the node's locked PMP entries
// refuse is refused as a window too, rather than faulting the task it is handed to, and so is a device that
// another node's composition names.

#include <kickos/arch/arch.h>
#include <kickos/sys/partition_gate.h>

#include <stddef.h>
#include <stdint.h>

#include "node_rows.h"

extern "C" int arch_window_gate_open(uintptr_t base, size_t size)
{
    if (kickos::rv64::node_rows_open(kickos_gate_rows, kickos_gate_row_count, KICKOS_AMP_NODE_ID, base, size))
    {
        return 1;
    }
    return 0;
}
