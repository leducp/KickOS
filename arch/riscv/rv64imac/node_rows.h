// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What an AMP node opens to a window, over the rows its locked PMP entries were made from
// (<kickos/sys/partition_gate.h>), which stand in the order a hart checks its entries.

#ifndef KICKOS_ARCH_RISCV_RV64IMAC_NODE_ROWS_H
#define KICKOS_ARCH_RISCV_RV64IMAC_NODE_ROWS_H

#include <kickos/sys/partition_gate.h>

#include <stdint.h>

namespace kickos::rv64
{
    // Whether node `node` may read and write all of [base, base + size). The first row that meets the range
    // decides it and must hold all of it. What no row meets is open to node 0 alone.
    constexpr bool node_rows_open(kickos_gate_row const* rows, uint16_t count, uint32_t node, uint64_t base,
                                  uint64_t size)
    {
        constexpr uint32_t READ_WRITE = KICKOS_GATE_R | KICKOS_GATE_W;
        for (uint16_t i = 0; i < count; i++)
        {
            kickos_gate_row const& row = rows[i];
            // No sum: a size a caller chose could wrap one.
            bool const starts_in = base >= row.base and base - row.base < row.size;
            bool const runs_into = base < row.base and row.base - base < size;
            if (row.node != node or not(starts_in or runs_into))
            {
                continue;
            }
            return starts_in and size <= row.size - (base - row.base) and (row.access & READ_WRITE) == READ_WRITE;
        }
        return node == 0u;
    }
}

#endif
