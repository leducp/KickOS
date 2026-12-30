// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/arch/arch.h>
#include <kickos/chip_limits.h>

#include "chip_tables.h"
#include "nocache_rule.h"

struct arch_reserved_span arch_reserved_blocks(void)
{
    return kickos::chip::reserved_blocks;
}

struct arch_reserved_span arch_window_apertures(void)
{
    return kickos::chip::window_apertures;
}

struct arch_reserved_span arch_bus_master_apertures(void)
{
    return kickos::chip::bus_master_apertures;
}

struct arch_reserved_span arch_port_apertures(void)
{
    return kickos::chip::port_apertures;
}

// A build with page tables answers in arch_mpu_none.cc.
#if not KICKOS_HAVE_ASPACE
int arch_mpu_nocache_support(void)
{
    return kickos::arch::nocache_support(KICKOS_HAVE_MPU != 0, KICKOS_CHIP_MEMORY_TYPE != 0,
                                         KICKOS_CHIP_DCACHE != 0);
}
#endif

#if not KICKOS_CHIP_SILENT_BUS_GATE and not KICKOS_ARCH_NODE_GATE
int arch_window_gate_open(uintptr_t base, size_t size)
{
    (void)base;
    (void)size;
    return 1;
}
#endif
