// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The arena and the region unit under the real system-call layer at the preset's region
// posture. The arena hands out blocks of a host array the gate fills beforehand, and the
// region unit rounds a block to 256 bytes, so a block's extent passes the bytes it was asked
// for.

#include <string.h>

#include <kickos/arch/arch.h>
#include <kickos/domain.h>

#include "region_seam.h"

#ifndef KSEAM_REAL_DOMAIN
#define KSEAM_REAL_DOMAIN 0
#endif

namespace kickos
{
    namespace testfix
    {
#if defined(KSEAM_ARENA_AT)
        // The gate's link places this section at KSEAM_ARENA_AT, where its posture's constants
        // put memory the kernel compares against.
        alignas(256) unsigned char g_arena[ARENA_BYTES] __attribute__((section(".kseam_arena")));
#else
        alignas(256) unsigned char g_arena[ARENA_BYTES];
#endif
        size_t g_arena_used = 0;
        size_t g_arena_carved = 0;
        uint32_t g_loads = 0;
        uint32_t g_loaded_devices = 0;
    }

#if not KSEAM_REAL_DOMAIN
    Domain* domain_kernel(void)
    {
        return nullptr;
    }

    size_t domain_region_count(Domain const* d)
    {
        if (d == nullptr)
        {
            return 0;
        }
        return d->region_count;
    }

    arch_mpu_region const* domain_region_at(Domain const* d, size_t i)
    {
        return &d->regions[i];
    }
#endif
}

extern "C"
{
    void* arch_ram_alloc(size_t size)
    {
        using kickos::testfix::g_arena;
        using kickos::testfix::g_arena_used;
        size_t const extent = arch_ram_region_size(size);
        if (g_arena_used + extent > sizeof(g_arena) - kickos::testfix::g_arena_carved)
        {
            return nullptr;
        }
        void* const p = &g_arena[g_arena_used];
        g_arena_used += extent;
        return p;
    }

    void arch_dma_confine(uintptr_t, uintptr_t, size_t) {}

    void* arch_ram_carve(size_t size, size_t align)
    {
        using kickos::testfix::g_arena;
        using kickos::testfix::g_arena_carved;
        uintptr_t const top = reinterpret_cast<uintptr_t>(g_arena) + sizeof(g_arena) - g_arena_carved;
        uintptr_t const at = (top - size) & ~static_cast<uintptr_t>(align - 1u);
        if (at < reinterpret_cast<uintptr_t>(g_arena) + kickos::testfix::g_arena_used)
        {
            return nullptr;
        }
        g_arena_carved = reinterpret_cast<uintptr_t>(g_arena) + sizeof(g_arena) - at;
        return reinterpret_cast<void*>(at);
    }

    uintptr_t arch_ram_base(void)
    {
        return reinterpret_cast<uintptr_t>(kickos::testfix::g_arena);
    }

    size_t arch_ram_size(void)
    {
        return sizeof(kickos::testfix::g_arena);
    }

    size_t arch_mpu_min_region(void)
    {
        return kickos::testfix::REGION_MIN;
    }

    int arch_mpu_region_pow2(void)
    {
        return 1;
    }

    bool arch_mpu_region_encodable(uintptr_t, size_t size)
    {
        return size != 0;
    }

    int arch_mpu_nocache_support(void)
    {
        return ARCH_MPU_NOCACHE_ALREADY;
    }

#if not KSEAM_REAL_DOMAIN
    size_t arch_domain_static_regions(struct arch_mpu_region*, size_t, size_t)
    {
        return 0;
    }
#endif

    void arch_mpu_apply_now(struct arch_mpu_region const* regions, size_t n,
                            struct arch_mpu_encoded const*, struct arch_mpu_slot const*)
    {
        kickos::testfix::g_loads++;
        kickos::testfix::g_loaded_devices = 0;
        for (size_t i = 0; i < n; i++)
        {
            if ((regions[i].attr & ARCH_MPU_DEV) != 0)
            {
                kickos::testfix::g_loaded_devices++;
            }
        }
    }
}
