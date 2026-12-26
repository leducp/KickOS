// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Rule 7: the grant path REFUSES a region that overlaps a kernel-reserved block: the arch's
// owns-for-life peripherals (timebase, IRQ controller, access-permission controllers, clock
// and reset gates), declared via arch_reserved_blocks.
//
// The checks compile only where memory protection is LIVE (KICKOS_MEMORY_ENFORCED), which a
// translating backend sets while carrying no region descriptors at all.

#ifndef KICKOS_GRANT_H
#define KICKOS_GRANT_H

#include <stddef.h>
#include <stdint.h>

#include <kickos/arch/arch.h> // ARCH_MPU_NOCACHE, arch_mpu_nocache_support
#include <kickos/config.h>    // the configuration umbrella

namespace kickos
{
    // The alias regions of a Cortex-M with bit-band (arch_bitband_present), the peripherals' first.
    inline constexpr struct arch_reserved_block BIT_BAND_ALIASES[] = {
        {0x42000000u, 0x2000000u},
        {0x22000000u, 0x2000000u},
    };
    // The peripherals the first one aliases, 32 bytes of it to each byte of theirs.
    inline constexpr struct arch_reserved_block BIT_BAND_DEVICES = {0x40000000u, 0x100000u};

    // Adjacency (a_last+1 == b_base) is NOT overlap: a grant may sit flush against a reserved
    // block (the mk64f PIT CH2 case). Callers pass non-wrapping ranges.
    inline bool grant_ranges_overlap(uintptr_t a_base, uintptr_t a_last,
                                     uintptr_t b_base, uintptr_t b_last)
    {
        return a_base <= b_last and b_base <= a_last;
    }

#if KICKOS_HAVE_ASPACE
    // Whether a mapping of `type` over the frames [pa, pa + size) carries that type. Where the
    // page entry carries none, the physical address's own attribute is the type: a chip-stated
    // aperture is uncached device memory, and nothing else is.
    bool grant_memtype_at(enum arch_map_memtype type, arch_phys_addr_t pa, size_t size);
#endif

    // A commit backend silently DROPS a region whose memory type it cannot encode, so an
    // unencodable ARCH_MPU_NOCACHE is refused here, in BOTH postures.
    //
    // THE QUESTION GOES TO WHICHEVER FAMILY COMMITS THE MAPPING: a translating board answers
    // ARCH_MPU_NOCACHE_REFUSED to the region query whatever its page tables can encode, and
    // its per-address answer is the map's (grant_memtype_at).
    inline bool grant_nocache_admissible(uint32_t attr)
    {
        if ((attr & ARCH_MPU_NOCACHE) == 0)
        {
            return true;
        }
#if KICKOS_HAVE_ASPACE
        return arch_aspace_memtype_support(ARCH_MAP_NOCACHE);
#else
        return arch_mpu_nocache_support() != ARCH_MPU_NOCACHE_REFUSED;
#endif
    }

    // Whether the mapping itself CARRIES the memory type: a page table always does, a region
    // set only where the descriptor has the field.
    inline bool grant_memtype_programmed(void)
    {
#if KICKOS_HAVE_ASPACE
        return true;
#else
        return arch_mpu_nocache_support() == ARCH_MPU_NOCACHE_PROGRAMMED;
#endif
    }

#if KICKOS_MEMORY_ENFORCED
    // Includes, on a bit-band chip, the alias image of a reserved block in the aliasable 1 MB
    // peripheral region. Size 0 touches nothing; a wrapping window fails closed.
    bool grant_hits_reserved(uintptr_t base, size_t size);

    // True iff [base, base+size) lies inside ONE chip-stated aperture, which holds no RAM.
    bool grant_window_in_aperture(uintptr_t base, size_t size);

#if KICKOS_HAVE_ASPACE
    // True iff [base, base+size) is whole granules inside ONE chip-stated aperture.
    bool grant_window_aperture_ok(uintptr_t base, size_t size);
#endif

    bool grant_window_bus_master(uintptr_t base, size_t size);

    // Full admission policy for ONE prospective committed region (data or MMIO):
    //   size 0 / wrap                              -> refuse
    //   hits a reserved block (every caller)       -> refuse   [Rule 7 core]
    //   memory type this chip cannot encode        -> refuse
    //   DEV : exactly-encodable + inside an aperture + not a bit-band alias, unless it is
    //         an aperture whole, in the peripherals' alias
    //   RAM : exactly encodable + confined to the user arena (every caller)
    // Nothing here asks who may have a device: a caller acting for a thread checks its AUTH_MEMORY
    // first.
    bool grant_region_admissible(uintptr_t base, size_t size, uint32_t attr);

    // Boot self-check: every reserved block is well-formed, the static grantable extents are
    // reserved-disjoint, and no aperture meets them.
    void grant_reserved_validate(void);
#else
    inline bool grant_hits_reserved(uintptr_t, size_t) { return false; }
    inline bool grant_window_in_aperture(uintptr_t, size_t) { return true; }
    inline bool grant_window_bus_master(uintptr_t, size_t) { return false; }
    // The memory-type arm survives with enforcement off.
    inline bool grant_region_admissible(uintptr_t, size_t, uint32_t attr)
    {
        return grant_nocache_admissible(attr);
    }
    inline void grant_reserved_validate(void) {}
#endif

    // The device arm every device window passes, at a spawn and at a task create: 0,
    // -KOS_EINVAL (empty, wrapping, outside every aperture, not one region) or -KOS_EPERM (the
    // kernel's own device, a bit-band alias that is no aperture whole, a window the chip's bus gate keeps closed,
    // arch_window_gate_open). Neither authority nor occupancy.
    int grant_device_window_admit(uintptr_t base, size_t size);
}

#endif
