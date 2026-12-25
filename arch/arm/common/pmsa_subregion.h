// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A window under the smallest region an ARMv6-M MPU names, as eighths of one: MPU_RASR.SRD leaves out
// any of the eight equal parts of a region of 256 bytes or more (RP-008371-DS-1, 2.4.8, MPU_RASR; Armv7-M
// ARM DDI 0403E.e, B3.5, "Sub-region support"). ARMv7-M names 32 bytes and has no such window.

#ifndef KICKOS_ARCH_ARM_COMMON_PMSA_SUBREGION_H
#define KICKOS_ARCH_ARM_COMMON_PMSA_SUBREGION_H

#include <stddef.h>
#include <stdint.h>

namespace kickos::arm
{
    constexpr size_t SUBREGIONS = 8u;
    constexpr size_t SUBREGION_FLOOR = 256u; // the smallest region with subregions
    constexpr unsigned RASR_SRD_SHIFT = 8u;

    // Whether [base, base + size) is whole eighths of one region of `min` bytes, and less than it.
    constexpr bool subregion_run(uintptr_t base, size_t size, size_t min)
    {
        if (min < SUBREGION_FLOOR or size == 0u or size >= min)
        {
            return false;
        }
        size_t const part = min / SUBREGIONS;
        return size % part == 0u and base % part == 0u and base % min + size <= min;
    }

    // MPU_RASR.SRD in place, for a subregion_run: a set bit leaves its eighth out.
    constexpr uint32_t subregion_disable(uintptr_t base, size_t size, size_t min)
    {
        size_t const part = min / SUBREGIONS;
        uint32_t const kept = ((1u << (size / part)) - 1u) << (base % min / part);
        return (~kept & 0xFFu) << RASR_SRD_SHIFT;
    }

    // arch_mpu_region_encodable of every ARM region unit, whose smallest region is `min` bytes, 0 for no
    // unit, and which names powers of two on their own alignment where `pow2` is set.
    constexpr bool region_encodable(uintptr_t base, size_t size, size_t min, bool pow2)
    {
        if (size == 0u)
        {
            return false;
        }
        if (min == 0u)
        {
            return base % 16u == 0u and size % 16u == 0u; // as arch_ram_region_admissible has it
        }
        if (not pow2)
        {
            return size % min == 0u and base % min == 0u;
        }
        return (size >= min and (size & (size - 1u)) == 0u and (base & (size - 1u)) == 0u)
               or subregion_run(base, size, min);
    }

    static_assert(subregion_run(0xD0000000u, 0x40u, 256u)
                  and subregion_disable(0xD0000000u, 0x40u, 256u) == 0xFC00u);
    static_assert(not subregion_run(0xD00000E0u, 0x40u, 256u), "it runs into the next region");
    static_assert(not subregion_run(0xD0000000u, 0x40u, 32u), "a unit that names it as a region");
}

#endif
