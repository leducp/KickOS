// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Rule 7 predicates over the REAL kernel/grant/grant.cc and a reserved table planted here:
// every edge of the overlap matrix, two flush blocks among them, the bit-band images, and the
// RAM and device admission a reserved block and the arena decide.

#include <kickos/grant.h>

#include <gtest/gtest.h>

#include <stddef.h>
#include <stdint.h>

#include "grant_seam.h"

namespace
{
    // Two blocks flush against each other, and a third apart above them, all inside the 1 MB
    // bit-band peripheral region.
    constexpr uintptr_t LOW = 0x40010000u;
    constexpr size_t LOW_SIZE = 0x400u;
    constexpr uintptr_t FLUSH = LOW + LOW_SIZE;
    constexpr size_t FLUSH_SIZE = 0x400u;
    constexpr uintptr_t HIGH = 0x40020000u;
    constexpr size_t HIGH_SIZE = 0x100u;
    constexpr uintptr_t HIGH_END = HIGH + HIGH_SIZE;
    constexpr arch_reserved_block BLOCKS[] = {
        {HIGH, HIGH_SIZE}, {LOW, LOW_SIZE}, {FLUSH, FLUSH_SIZE}};

    constexpr uintptr_t PERI_BASE = 0x40000000u;
    constexpr uintptr_t PERI_END = 0x40100000u;
    constexpr uintptr_t PERI_ALIAS = 0x42000000u;
    constexpr uintptr_t SRAM_ALIAS = 0x22000000u;
    constexpr uintptr_t BITS_PER_WORD = 32u;

    constexpr uintptr_t alias_of(uintptr_t peripheral)
    {
        return PERI_ALIAS + (peripheral - PERI_BASE) * BITS_PER_WORD;
    }

    // A block just past the peripheral region: it has no bit-band image, so the address its
    // formula would give names nothing.
    constexpr uintptr_t PAST_PERI = PERI_END;
    constexpr size_t PAST_PERI_SIZE = 0x100u;
    constexpr arch_reserved_block BLOCKS_AND_PAST_PERI[] = {
        {HIGH, HIGH_SIZE}, {LOW, LOW_SIZE}, {FLUSH, FLUSH_SIZE}, {PAST_PERI, PAST_PERI_SIZE}};

    constexpr uintptr_t IN_ARENA = ARENA_BASE + 0x2000u;
    constexpr size_t IN_ARENA_SIZE = 0x100u;
    constexpr arch_reserved_block ARENA_BLOCK[] = {{IN_ARENA, IN_ARENA_SIZE}};

    constexpr uintptr_t DEVICE = PERI_BASE;
    constexpr size_t DEVICE_SIZE = 0x1000u;
    constexpr uintptr_t WRAPPING = UINTPTR_MAX - 0xFu;
    constexpr size_t WRAP_SIZE = 0x20u;

    constexpr uint32_t RW = ARCH_MPU_R | ARCH_MPU_W;
    constexpr uint32_t DEV = ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_DEV;

    class ReservedOverlap : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            g_region_seam.reserved = arch_reserved_span(BLOCKS);
        }

        void TearDown() override
        {
            g_region_seam.reserved = arch_reserved_span();
            g_region_seam.bitband = 0;
        }

        static bool hits(uintptr_t base, size_t size)
        {
            return kickos::grant_hits_reserved(base, size);
        }

        static bool admitted(uintptr_t base, size_t size, uint32_t attr)
        {
            return kickos::grant_region_admissible(base, size, attr);
        }
    };

    TEST_F(ReservedOverlap, a_grant_meeting_a_block_anywhere_hits_it)
    {
        EXPECT_TRUE(hits(LOW, LOW_SIZE)) << "equal";
        EXPECT_TRUE(hits(LOW + 4u, 8u)) << "contained";
        EXPECT_TRUE(hits(LOW - 4u, 8u)) << "straddling the low edge";
        EXPECT_TRUE(hits(LOW - 1u, 2u)) << "its last byte the block's first";
        EXPECT_TRUE(hits(HIGH_END - 1u, 2u)) << "its first byte the block's last";
        EXPECT_TRUE(hits(LOW, 1u)) << "the lowest block's first byte";
        EXPECT_TRUE(hits(HIGH_END - 1u, 1u)) << "the highest block's last byte";
    }

    TEST_F(ReservedOverlap, a_grant_beside_every_block_hits_none)
    {
        EXPECT_FALSE(hits(LOW - 0x10u, 0x10u)) << "adjacent below the lowest";
        EXPECT_FALSE(hits(HIGH_END, 0x10u)) << "adjacent above the highest";
        EXPECT_FALSE(hits(HIGH_END + 0x100000u, 0x10u)) << "well clear above";
        EXPECT_FALSE(hits(FLUSH + FLUSH_SIZE, HIGH - (FLUSH + FLUSH_SIZE)))
            << "the whole gap between the flush pair and the block above";
    }

    TEST_F(ReservedOverlap, two_flush_blocks_leave_no_gap_at_their_seam)
    {
        EXPECT_TRUE(hits(FLUSH - 1u, 2u)) << "across the seam";
        EXPECT_TRUE(hits(FLUSH, 1u)) << "the second block's first byte";
        EXPECT_TRUE(hits(FLUSH - 1u, 1u)) << "the first block's last byte";
    }

    TEST_F(ReservedOverlap, an_empty_grant_touches_nothing_and_a_wrapping_one_fails_closed)
    {
        EXPECT_FALSE(hits(LOW, 0u));
        EXPECT_TRUE(hits(WRAPPING, WRAP_SIZE));
    }

    TEST_F(ReservedOverlap, a_peripheral_block_is_hit_through_its_bit_band_image)
    {
        uintptr_t const image_end = alias_of(HIGH_END);
        EXPECT_FALSE(hits(alias_of(LOW), 4u)) << "a chip with no bit-band";
        g_region_seam.bitband = 1;
        EXPECT_TRUE(hits(alias_of(LOW), 4u));
        EXPECT_TRUE(hits(image_end - 4u, 4u)) << "the highest block's image, last word";
        EXPECT_FALSE(hits(image_end, 4u)) << "the word past it";
        EXPECT_FALSE(hits(alias_of(LOW) - 4u, 4u)) << "the word before the lowest's image";
    }

    TEST_F(ReservedOverlap, a_block_outside_the_peripheral_region_has_no_bit_band_image)
    {
        g_region_seam.reserved = arch_reserved_span(BLOCKS_AND_PAST_PERI);
        g_region_seam.bitband = 1;
        EXPECT_TRUE(hits(PAST_PERI, PAST_PERI_SIZE)) << "the block itself";
        EXPECT_FALSE(hits(alias_of(PAST_PERI), 4u));
    }

    TEST_F(ReservedOverlap, a_device_window_on_a_bit_band_alias_is_refused)
    {
        EXPECT_TRUE(admitted(PERI_ALIAS, DEVICE_SIZE, DEV)) << "a chip with no bit-band";
        EXPECT_TRUE(admitted(SRAM_ALIAS, DEVICE_SIZE, DEV)) << "a chip with no bit-band";
        g_region_seam.bitband = 1;
        EXPECT_FALSE(admitted(PERI_ALIAS, DEVICE_SIZE, DEV)) << "the peripheral alias";
        EXPECT_FALSE(admitted(SRAM_ALIAS, DEVICE_SIZE, DEV)) << "the SRAM alias";
    }

    // A chip states an alias window as an aperture of its own to grant it.
    TEST_F(ReservedOverlap, a_bit_band_alias_that_is_an_aperture_whole_is_a_device_window)
    {
        g_region_seam.bitband = 1;
        struct arch_reserved_block const alone[] = {{PERI_ALIAS, 2u * DEVICE_SIZE},
                                                    {SRAM_ALIAS, DEVICE_SIZE},
                                                    {alias_of(LOW), DEVICE_SIZE}};
        struct arch_reserved_span const stated = g_region_seam.apertures;
        g_region_seam.apertures = arch_reserved_span(alone);
        EXPECT_TRUE(admitted(PERI_ALIAS, 2u * DEVICE_SIZE, DEV));
        EXPECT_FALSE(admitted(PERI_ALIAS, DEVICE_SIZE, DEV)) << "half of it";
        EXPECT_FALSE(admitted(SRAM_ALIAS, DEVICE_SIZE, DEV)) << "the SRAM's alias, whatever is stated";
        EXPECT_FALSE(admitted(alias_of(LOW), DEVICE_SIZE, DEV)) << "a reserved block's, whatever is stated";
        g_region_seam.apertures = stated;
    }

    TEST_F(ReservedOverlap, a_reserved_block_is_no_device_window)
    {
        EXPECT_FALSE(admitted(LOW, LOW_SIZE, DEV));
        EXPECT_TRUE(admitted(HIGH_END, HIGH_SIZE, DEV)) << "the device beside it";
    }

    TEST_F(ReservedOverlap, a_reserved_block_inside_the_arena_is_no_ram_grant)
    {
        g_region_seam.reserved = arch_reserved_span(ARENA_BLOCK);
        EXPECT_FALSE(admitted(IN_ARENA, IN_ARENA_SIZE, RW));
        EXPECT_TRUE(admitted(IN_ARENA + IN_ARENA_SIZE, IN_ARENA_SIZE, RW))
            << "the region beside it";
    }

    TEST_F(ReservedOverlap, a_device_window_lies_inside_one_aperture)
    {
        uintptr_t const top = APERTURE_BASE + APERTURE_SIZE;
        EXPECT_TRUE(admitted(top - DEVICE_SIZE, DEVICE_SIZE, DEV))
            << "the aperture's last window";
        EXPECT_FALSE(admitted(ARENA_BASE, DEVICE_SIZE, DEV)) << "the arena's RAM";
        EXPECT_FALSE(admitted(top, DEVICE_SIZE, DEV)) << "past the aperture";
        EXPECT_FALSE(admitted(APERTURE_BASE - DEVICE_SIZE, 2u * DEVICE_SIZE, DEV))
            << "across its low edge";
        EXPECT_TRUE(kickos::grant_window_in_aperture(APERTURE_BASE, APERTURE_SIZE));
        EXPECT_FALSE(kickos::grant_window_in_aperture(APERTURE_BASE, 0u)) << "empty";
        EXPECT_FALSE(kickos::grant_window_in_aperture(WRAPPING, WRAP_SIZE)) << "wrapping";
    }

    TEST_F(ReservedOverlap, a_chip_stating_no_aperture_admits_no_device_window)
    {
        struct arch_reserved_span const stated = g_region_seam.apertures;
        g_region_seam.apertures = arch_reserved_span();
        EXPECT_FALSE(admitted(DEVICE, DEVICE_SIZE, DEV));
        g_region_seam.apertures = stated;
        EXPECT_TRUE(admitted(DEVICE, DEVICE_SIZE, DEV));
    }

    TEST_F(ReservedOverlap, a_ram_grant_is_one_region_inside_the_arena_for_every_caller)
    {
        uintptr_t const block = ARENA_BASE + 0x1000u;
        uintptr_t const below = 0x1000u;
        uintptr_t const past_top = ARENA_BASE + ARENA_SIZE;
        EXPECT_TRUE(admitted(block, ARENA_REGION, RW));
        EXPECT_FALSE(admitted(block + 1u, ARENA_REGION, RW)) << "a base inside a region";
        EXPECT_FALSE(admitted(below, below, RW)) << "below the arena";
        EXPECT_FALSE(admitted(past_top, ARENA_REGION, RW)) << "past the arena's top";
        EXPECT_FALSE(admitted(WRAPPING, WRAP_SIZE, RW)) << "wrapping";
        EXPECT_FALSE(admitted(ARENA_BASE, 0u, RW)) << "empty";
    }
}
