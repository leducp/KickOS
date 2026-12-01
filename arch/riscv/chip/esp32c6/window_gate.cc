// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// arch_window_gate_open on both ESP32-C6 nodes: a window is open where a row of this node's opens it
// and no bus master's block meets it.

#include <kickos/arch/arch.h>
#include <kickos/sys/partition_gate.h>

#include <stddef.h>
#include <stdint.h>

#include "apm_rows.h"

namespace
{
#if KICKOS_RV32_LP
    constexpr uint8_t OWN_NODE = kickos::esp32c6::apm::LP_NODE;
#else
    constexpr uint8_t OWN_NODE = kickos::esp32c6::apm::HP_NODE;
#endif
}

extern "C" int arch_window_gate_open(uintptr_t base, size_t size)
{
    namespace apm = kickos::esp32c6::apm;
    if (apm::admits(kickos_gate_rows, kickos_gate_row_count, arch_bus_master_apertures(), OWN_NODE, base, size))
    {
        return 1;
    }
    return 0;
}
