// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// See region_seam.h.

#include "region_seam.h"

#include "../../../arch/arm/common/pmsa_subregion.h"

extern "C"
{
    uintptr_t arch_ram_base(void) { return g_region_seam.ram_base; }
    size_t arch_ram_size(void) { return g_region_seam.ram_size; }
    size_t arch_mpu_min_region(void) { return g_region_seam.min_region; }
    int arch_mpu_region_pow2(void) { return g_region_seam.pow2; }
    int arch_mpu_nocache_support(void) { return g_region_seam.nocache; }
    struct arch_reserved_span arch_reserved_blocks(void) { return g_region_seam.reserved; }
    struct arch_reserved_span arch_window_apertures(void) { return g_region_seam.apertures; }
    struct arch_reserved_span arch_bus_master_apertures(void) { return g_region_seam.bus_masters; }
    int arch_bitband_present(void) { return g_region_seam.bitband; }

    int arch_window_gate_open(uintptr_t base, size_t size)
    {
        if (g_region_seam.gate == nullptr)
        {
            return 1;
        }
        return g_region_seam.gate(base, size);
    }

    bool arch_mpu_region_encodable(uintptr_t base, size_t size)
    {
        // Every unit the seam stands for names a region as the ARM ones do, eighths aside, which no
        // other has a region large enough for.
        return kickos::arm::region_encodable(base, size, g_region_seam.min_region, g_region_seam.pow2 != 0);
    }
}
