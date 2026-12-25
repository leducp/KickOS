// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/grant.h>

#include <kickos/sys/errno.h>

#if KICKOS_HAVE_ASPACE or KICKOS_MEMORY_ENFORCED
namespace kickos
{
    namespace
    {
        bool inside_one_aperture(uintptr_t base, size_t size)
        {
            uintptr_t const last = base + size - 1u;
            if (size == 0 or last < base)
            {
                return false;
            }
            for (struct arch_reserved_block const& a : arch_window_apertures())
            {
                if (base >= a.base and last <= a.base + a.size - 1u)
                {
                    return true;
                }
            }
            return false;
        }
    }

#if KICKOS_HAVE_ASPACE
    bool grant_memtype_at(enum arch_map_memtype type, arch_phys_addr_t pa, size_t size)
    {
        if (not arch_aspace_memtype_support(type))
        {
            return false;
        }
        if (type == ARCH_MAP_NORMAL or arch_aspace_entry_memtype())
        {
            return true;
        }
        return inside_one_aperture(static_cast<uintptr_t>(pa), size);
    }
#endif
}
#endif

#if KICKOS_MEMORY_ENFORCED

#include <kickos/ampshare.h>
#include <kickos/arch/arch.h>
#include <kickos/domain.h> // arch_domain_static_regions
#include <kickos/image.h>
#include <kickos/kernel.h> // KICKOS_ASSERT

namespace kickos
{
    namespace
    {
        // Cortex-M bit-band: a word in the 1 MB peripheral region [0x40000000,
        // 0x40100000) is mirrored bit-per-word in the alias [0x42000000,0x44000000)
        // at  alias = 0x42000000 + (addr - 0x40000000) * 32. The SRAM twin aliases
        // [0x20000000,0x20100000) into [0x22000000,0x24000000). Present only where
        // arch_bitband_present() reports it (M3/M4).
        constexpr uintptr_t BB_PERI_BASE = 0x40000000u;
        constexpr uintptr_t BB_PERI_LAST = 0x400FFFFFu; // last byte that has an alias
        constexpr uintptr_t BB_PERI_ALIAS_BASE = 0x42000000u;
        constexpr uintptr_t BB_PERI_ALIAS_LAST = 0x43FFFFFFu; // [0x42000000,0x44000000)
        constexpr uintptr_t BB_SRAM_ALIAS_BASE = 0x22000000u;
        constexpr uintptr_t BB_SRAM_ALIAS_LAST = 0x23FFFFFFu; // [0x22000000,0x24000000)

        // Whether the window is one of the chip's apertures whole. A bit-band alias is granted in
        // no other shape: part of a row, or a span over two, is refused.
        bool is_an_aperture(uintptr_t base, size_t size)
        {
            for (struct arch_reserved_block const& a : arch_window_apertures())
            {
                if (a.base == base and a.size == size)
                {
                    return true;
                }
            }
            return false;
        }
    }

    bool grant_hits_reserved(uintptr_t base, size_t size)
    {
        if (size == 0)
        {
            return false; // an empty window touches nothing
        }
        uintptr_t const last = base + size - 1u;
        if (last < base)
        {
            return true; // wraps 2^32; inadmissible, fail closed
        }
        struct arch_reserved_span const reserved = arch_reserved_blocks();
        int const bitband = arch_bitband_present();
        for (struct arch_reserved_block const& b : reserved)
        {
            uintptr_t const b_base = b.base;
            uintptr_t const b_last = b.base + b.size - 1u;
            if (grant_ranges_overlap(base, last, b_base, b_last))
            {
                return true;
            }
            // A reserved peripheral block is ALSO reachable through its bit-band
            // alias image, so a grant touching that image would poke the reserved
            // registers one bit at a time. Gate the x32 multiply behind the fully-
            // in-region test so neither the (base-0x40000000)*32 offset nor the
            // size*32 span can overflow (both bounded by the 1 MB region).
            if (bitband != 0 and b_base >= BB_PERI_BASE and b_last <= BB_PERI_LAST)
            {
                uintptr_t const alias_base =
                    BB_PERI_ALIAS_BASE + (b_base - BB_PERI_BASE) * 32u;
                uintptr_t const alias_last = alias_base + b.size * 32u - 1u;
                if (grant_ranges_overlap(base, last, alias_base, alias_last))
                {
                    return true;
                }
            }
        }
        return false;
    }

    bool grant_window_in_aperture(uintptr_t base, size_t size)
    {
        return inside_one_aperture(base, size);
    }

#if KICKOS_HAVE_ASPACE
    bool grant_window_aperture_ok(uintptr_t base, size_t size)
    {
        size_t const g = arch_aspace_granule();
        if ((base % g) != 0 or (size % g) != 0)
        {
            return false;
        }
        return grant_window_in_aperture(base, size);
    }

#endif

    bool grant_window_bus_master(uintptr_t base, size_t size)
    {
        uintptr_t const last = base + size - 1u;
        for (struct arch_reserved_block const& a : arch_bus_master_apertures())
        {
            if (grant_ranges_overlap(base, last, a.base, a.base + a.size - 1u))
            {
                return true;
            }
        }
        return false;
    }

    bool grant_region_admissible(uintptr_t base, size_t size, uint32_t attr)
    {
        // grant_hits_reserved answers size 0 as touching nothing, so that refusal is here.
        if (size == 0)
        {
            return false;
        }
        // Rule 7 core: a grant touching ANY reserved block is refused UNCONDITIONALLY. A
        // wrapping range is refused there as well.
        if (grant_hits_reserved(base, size))
        {
            return false;
        }
        uintptr_t const last = base + size - 1u;
        // Memory TYPE, ahead of either geometry arm: a backend that cannot encode the type
        // drops the descriptor silently at commit, so the refusal happens here or nowhere.
        if (not grant_nocache_admissible(attr))
        {
            return false;
        }
        if ((attr & ARCH_MPU_DEV) != 0)
        {
            // Exactly one MPU descriptor with no rounding: a rounded window over-grants the
            // neighbouring registers.
            if (not arch_mpu_region_encodable(base, size)
                or not grant_window_in_aperture(base, size))
            {
                return false;
            }
            // On a bit-band chip a window meeting the SRAM's alias is refused, and one meeting the
            // peripherals' unless the chip file states it as an aperture of its own. The alias of a
            // reserved block is refused above whatever the chip file states. DEV-only, hence here
            // and not in hits_reserved.
            if (arch_bitband_present() != 0)
            {
                if ((grant_ranges_overlap(base, last, BB_PERI_ALIAS_BASE, BB_PERI_ALIAS_LAST)
                     and not is_an_aperture(base, size))
                    or grant_ranges_overlap(base, last, BB_SRAM_ALIAS_BASE, BB_SRAM_ALIAS_LAST))
                {
                    return false;
                }
            }
            return true;
        }
        // RAM data grant: the block must be nameable by ONE descriptor, else the programmed
        // window covers a span the caller did not ask for (a PMSA/NAPOT descriptor snaps an
        // unaligned base downwards). Geometry only: arena confinement is the check below.
        if (not arch_ram_region_admissible(base, size))
        {
            return false;
        }
        // Choice 10C: confine RAM to the user arena for EVERY caller. Guard an absent arena
        // (arch_ram_size() == 0 -> nothing admissible).
        size_t const ram_size = arch_ram_size();
        if (ram_size == 0)
        {
            return false;
        }
        uintptr_t const ram_base = arch_ram_base();
        uintptr_t const ram_last = ram_base + ram_size - 1u;
#if KICKOS_AMP_SHARE
        // Outside the arena, the partition's user share alone: its holder is the reservation's
        // question, asked beside this one.
        if (amp_share_holds(base, size))
        {
            return true;
        }
#endif
        return base >= ram_base and last <= ram_last;
    }

    void grant_reserved_validate(void)
    {
        struct arch_reserved_span const reserved = arch_reserved_blocks();
        // arch_ram_region_size and arch_ram_region_admissible mask with min - 1.
        size_t const min = arch_mpu_min_region();
        KICKOS_ASSERT(min == 0 or (min & (min - 1u)) == 0);
        // Each declared block must be well-formed.
        for (struct arch_reserved_block const& b : reserved)
        {
            KICKOS_ASSERT(b.size != 0);
            KICKOS_ASSERT(b.base + b.size - 1u >= b.base);
        }
        // The static grantable extents must be reserved-disjoint: a legitimate grant
        // of app memory must never be refused, and the kernel must never have reserved
        // a block that overlaps the arena / app image it hands out.
        size_t const ram_size = arch_ram_size();
        if (ram_size != 0)
        {
            KICKOS_ASSERT(not grant_hits_reserved(arch_ram_base(), ram_size));
        }
        // An aperture over grantable RAM would admit that RAM as a device window.
        for (struct arch_reserved_block const& a : arch_window_apertures())
        {
            uintptr_t const last = a.base + a.size - 1u;
            KICKOS_ASSERT(a.size != 0 and last >= a.base);
            if (ram_size != 0)
            {
                KICKOS_ASSERT(not grant_ranges_overlap(a.base, last, arch_ram_base(),
                                                       arch_ram_base() + ram_size - 1u));
            }
        }
        // Every image's static regions, as above.
        for (size_t image = 0; image < image_count(); image++)
        {
            struct arch_mpu_region statics[KICKOS_MPU_MAX_REGIONS];
            size_t const n = arch_domain_static_regions(statics, KICKOS_MPU_MAX_REGIONS, image);
            for (size_t i = 0; i < n; i++)
            {
                struct arch_mpu_region const& r = statics[i];
                KICKOS_ASSERT(not grant_hits_reserved(r.base, r.size));
                for (struct arch_reserved_block const& a : arch_window_apertures())
                {
                    KICKOS_ASSERT(r.size == 0
                                  or not grant_ranges_overlap(a.base, a.base + a.size - 1u,
                                                              r.base, r.base + r.size - 1u));
                }
            }
        }
    }
}

#endif // KICKOS_MEMORY_ENFORCED

namespace kickos
{
    int grant_device_window_admit(uintptr_t base, size_t size)
    {
        if (size == 0 or base + size < base)
        {
            return -KOS_EINVAL;
        }
#if KICKOS_HAVE_ASPACE
        // Whole granules inside an aperture the chip states, which holds no RAM: a window over
        // RAM would hand the task whatever frames sit there.
        if (not grant_window_aperture_ok(base, size))
        {
            return -KOS_EINVAL;
        }
        if (grant_hits_reserved(base, size))
        {
            return -KOS_EPERM; // the kernel's own device
        }
        if (not grant_memtype_at(ARCH_MAP_DEVICE, static_cast<arch_phys_addr_t>(base), size))
        {
            return -KOS_ENOTSUP;
        }
#else
        // Inside an aperture the chip states, which holds no RAM, as a translating build asks.
        if (not arch_mpu_region_encodable(base, size) or not grant_window_in_aperture(base, size))
        {
            return -KOS_EINVAL;
        }
        if (not grant_region_admissible(base, size, ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_DEV))
        {
            return -KOS_EPERM; // reserved block / bit-band alias
        }
#endif
        if (arch_window_gate_open(base, size) == 0)
        {
            return -KOS_EPERM;
        }
        return 0;
    }
}
