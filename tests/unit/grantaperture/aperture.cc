// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The spawn's device-window admission (grant_device_window_admit, kernel/grant/grant.cc) over a
// chip's own tables, which CMake includes ahead of this file with the chip's case list: the host
// build's own tables are the sim's. A chip that translates is built with KICKOS_HAVE_ASPACE.

#include <kickos/grant.h>
#include <kickos/sys/errno.h>

#include "region_seam.h"

// Included for its rules alone: the kernel's own declarations of the structures are above.
#undef KICKOS_SYS_IMAGE_H
#include "../imagecheck/image_rules.h"

#include <gtest/gtest.h>

#include <stddef.h>
#include <stdint.h>

RegionSeam g_region_seam = {.min_region = KICKOS_CHIP_REGION_GRANULE,
                            .pow2 = KICKOS_CHIP_REGION_POW2,
                            .reserved = kickos::chip::reserved_blocks,
                            .apertures = kickos::chip::window_apertures,
                            .bus_masters = kickos::chip::bus_master_apertures,
#if defined(CASE_BITBAND)
                            .bitband = 1,
#endif
#if defined(CASE_GATE)
                            .bitband = 0,
                            .gate = CASE_GATE
#endif
};

#if KICKOS_HAVE_ASPACE
constexpr size_t PAGE = 4096u;
extern "C"
{
    size_t arch_aspace_granule(void) { return PAGE; }
    bool arch_aspace_memtype_support(enum arch_map_memtype) { return true; }
    bool arch_aspace_entry_memtype(void) { return true; }
}
#endif

namespace
{
    TEST(GrantAperture, each_window_answers_its_errno)
    {
        for (ApertureCase const& c : CASES)
        {
            EXPECT_EQ(kickos::grant_device_window_admit(c.base, c.size), c.answer) << c.name;
        }
    }

    using Rules = image_rules::Rules<image_rules::Bits64>;

    void list(Rules::List<Rules::Span>& into, struct arch_reserved_span rows)
    {
        for (struct arch_reserved_block const& a : rows)
        {
            into.append(Rules::span(a.base, a.base + a.size));
        }
    }

    // Whether the link's rules take a declared device window, over the tables the kernel's admission
    // reads.
    bool link_takes(uintptr_t base, size_t size)
    {
        static Rules::Bounds b;
        b = {};
        b.enforced = true;
        list(b.apertures, g_region_seam.apertures);
        list(b.reserved, g_region_seam.reserved);
        if (g_region_seam.bitband != 0)
        {
            struct arch_reserved_block const (&alias)[2] = kickos::BIT_BAND_ALIASES;
            b.device_alias.append(Rules::span(alias[0].base, alias[0].base + alias[0].size));
            b.sram_alias.append(Rules::span(alias[1].base, alias[1].base + alias[1].size));
            // As tools/image_check.py adds them.
            struct arch_reserved_block const& at = kickos::BIT_BAND_DEVICES;
            for (struct arch_reserved_block const& r : g_region_seam.reserved)
            {
                if (r.base >= at.base and r.base + r.size <= at.base + at.size)
                {
                    uintptr_t const image = alias[0].base + (r.base - at.base) * 32u;
                    b.reserved.append(Rules::span(image, image + r.size * 32u));
                }
            }
        }
#if KICKOS_HAVE_ASPACE
        b.device_unit = Rules::unit(PAGE, false);
#else
        b.device_unit = Rules::unit(g_region_seam.min_region, g_region_seam.pow2 != 0);
        if (b.device_unit.granule == 0)
        {
            b.device_unit.granule = 1;
        }
#endif
        Rules::Grant g{};
        g.kind = image_rules::KOS_DECL_DEVICE;
        g.base = base;
        g.size = static_cast<uint32_t>(size);
        return Rules::grant_refusal(b, g) == nullptr;
    }

    // Every window of a few sizes around each edge of the tables, which the link's rules and the
    // kernel must take or refuse alike. The bus gate is the kernel's alone.
    size_t disagreements(size_t* asked)
    {
        std::vector<uintptr_t> edges;
        for (struct arch_reserved_span const& rows : {g_region_seam.apertures, g_region_seam.reserved,
                                                      arch_reserved_span(kickos::BIT_BAND_ALIASES)})
        {
            for (struct arch_reserved_block const& a : rows)
            {
                edges.push_back(a.base);
                edges.push_back(a.base + a.size);
            }
        }
        size_t apart = 0;
        for (uintptr_t const edge : edges)
        {
            for (size_t const size : {0x0u, 0x10u, 0x20u, 0x30u, 0x100u, 0x400u, 0x1000u, 0x4000u})
            {
                for (uintptr_t const base : {edge - size, edge - 0x10u, edge, edge + 0x10u, edge + size})
                {
                    bool const kernel = kickos::grant_device_window_admit(base, size) == 0;
                    if (kernel != link_takes(base, size))
                    {
                        apart++;
                        ADD_FAILURE() << std::hex << base << " of " << size << ": the kernel says " << kernel;
                    }
                    (*asked)++;
                }
            }
        }
        return apart;
    }

    TEST(GrantAperture, the_link_s_rules_answer_as_the_kernel_over_the_chip_s_tables)
    {
        RegionSeam const chip = g_region_seam;
        g_region_seam.gate = nullptr;
        size_t asked = 0;
        EXPECT_EQ(disagreements(&asked), 0u);
        EXPECT_GT(asked, 0u);
        g_region_seam = chip;
    }

#if not KICKOS_HAVE_ASPACE
    // Apertures over both aliases, and one whole row of each, which only the peripherals' may be.
    TEST(GrantAperture, the_link_s_rules_answer_as_the_kernel_over_the_bit_band_aliases)
    {
        static constexpr struct arch_reserved_block WIDE[] = {
            {0x20000000u, 0x30000000u}, {0x42400200u, 0x100u}, {0x22400200u, 0x100u}};
        RegionSeam const chip = g_region_seam;
        g_region_seam.gate = nullptr;
        g_region_seam.apertures = WIDE;
        for (int const bitband : {0, 1})
        {
            g_region_seam.bitband = bitband;
            size_t asked = 0;
            EXPECT_EQ(disagreements(&asked), 0u) << "bit-band " << bitband;
        }
        g_region_seam = chip;
    }
#endif

#if defined(GRANT_CODE_MAP_BLOCKS)
    TEST(GrantAperture, each_code_map_block_answers_what_the_selftest_expects)
    {
        uintptr_t const blocks[] = {GRANT_CODE_MAP_BLOCKS};
        int const answers[] = {GRANT_CODE_MAP_ANSWERS};
        static_assert(sizeof(blocks) / sizeof(blocks[0]) == sizeof(answers) / sizeof(answers[0]));
        for (size_t i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++)
        {
            EXPECT_EQ(kickos::grant_device_window_admit(blocks[i], 0x1000u), answers[i])
                << std::hex << blocks[i];
        }
    }
#endif
}
