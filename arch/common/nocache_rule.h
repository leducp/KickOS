// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_ARCH_COMMON_NOCACHE_RULE_H
#define KICKOS_ARCH_COMMON_NOCACHE_RULE_H

#include <kickos/arch/arch.h>

namespace kickos::arch
{
    // The composition tool answers by the same rule (kickos_compose/composition.py,
    // nocache_support). A build that enforces no unit runs with the data cache off.
    constexpr enum arch_mpu_nocache nocache_support(bool enforced, bool memory_type, bool data_cache)
    {
        if (not enforced)
        {
            return ARCH_MPU_NOCACHE_ALREADY;
        }
        if (memory_type)
        {
            return ARCH_MPU_NOCACHE_PROGRAMMED;
        }
        if (data_cache)
        {
            return ARCH_MPU_NOCACHE_REFUSED;
        }
        return ARCH_MPU_NOCACHE_ALREADY;
    }
}

#endif
