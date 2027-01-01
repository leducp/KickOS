// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Pins the tick-to-ns anchor: the split Q32.32 multiply against a 128-bit product past the 2^32
// and 2^48 tick carries, the rounded reciprocal, `now` continuous across a reprice with only the
// ticks after the edge at the new rate, the 64-bit tick wrap, and hz == 0 leaving the anchor.
// And the cycles a one-shot is given for a delta, against the exact quotient.

#include <kickos/arch/clk_anchor.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <random>

namespace
{
    using kickos::arch_clk_anchor;
    using kickos::arch_clk_mul_q32;
    using kickos::arch_clk_rate_q32;
    using kickos::arch_clk_recip_q32;
    using kickos::KICKOS_NS_PER_SEC;

    constexpr uint32_t RATES[] = {10485760u, 42000000u, 60000000u, 100000000u,
                                  144000000u, 240000000u, 600000000u};

    uint64_t wide_mul_q32(uint64_t ticks, uint64_t mult_q32)
    {
        return static_cast<uint64_t>((static_cast<unsigned __int128>(ticks) * mult_q32) >> 32);
    }

    // floor(ticks * 1e9 / hz), the price the Q32.32 multiply approximates.
    uint64_t exact_ns(uint64_t ticks, uint32_t hz)
    {
        return static_cast<uint64_t>(static_cast<unsigned __int128>(ticks) * KICKOS_NS_PER_SEC /
                                     hz);
    }

    arch_clk_anchor anchor_at(uint32_t hz)
    {
        arch_clk_anchor a{};
        a.init(hz);
        return a;
    }
}

TEST(ClkAnchor, the_reciprocal_is_rounded_to_nearest)
{
    for (uint32_t const hz : RATES)
    {
        unsigned __int128 const num = static_cast<unsigned __int128>(KICKOS_NS_PER_SEC) << 32;
        unsigned __int128 const priced = static_cast<unsigned __int128>(arch_clk_recip_q32(hz)) * hz;
        unsigned __int128 diff = num - priced;
        if (priced > num)
        {
            diff = priced - num;
        }
        EXPECT_LE(static_cast<uint64_t>(diff), hz / 2u) << "hz=" << hz;
    }
}

TEST(ClkAnchor, the_split_multiply_equals_the_wide_product_past_every_carry)
{
    uint64_t const ticks[] = {0u,
                              1u,
                              0xFFFFFFFFull,
                              0x100000000ull,
                              0x100000001ull,
                              0x1FFFFFFFFull,
                              0xFFFFFFFFFFFFull,
                              0x1000000000000ull,
                              0x1000000000001ull,
                              0x123456789ABCDull,
                              0x7FFFFFFFFFFFFFFFull,
                              0xFFFFFFFFFFFFFFFFull};
    for (uint32_t const hz : RATES)
    {
        uint64_t const m = arch_clk_recip_q32(hz);
        for (uint64_t const t : ticks)
        {
            EXPECT_EQ(arch_clk_mul_q32(t, m), wide_mul_q32(t, m)) << "hz=" << hz << " t=" << t;
        }
    }
    std::mt19937_64 rng(0x4b69636b4f53ull);
    for (int i = 0; i < 100000; ++i)
    {
        uint64_t const t = rng() >> (rng() % 64u);
        uint64_t const m = rng() >> (rng() % 64u);
        ASSERT_EQ(arch_clk_mul_q32(t, m), wide_mul_q32(t, m)) << "t=" << t << " m=" << m;
    }
}

TEST(ClkAnchor, a_read_prices_the_ticks_since_init_within_the_reciprocal_error)
{
    uint64_t const ticks[] = {1u, 0x100000000ull, 0x1000000000000ull, 0x00FFFFFFFFFFFFFFull};
    for (uint32_t const hz : RATES)
    {
        arch_clk_anchor const a = anchor_at(hz);
        EXPECT_EQ(a.ns_from(0u), 0u);
        uint64_t const one_s = a.ns_from(hz);
        EXPECT_GE(one_s + 1u, KICKOS_NS_PER_SEC) << "hz=" << hz;
        EXPECT_LE(one_s, KICKOS_NS_PER_SEC + 1u) << "hz=" << hz;
        for (uint64_t const t : ticks)
        {
            // Half an ulp of the reciprocal per tick, plus the floor.
            uint64_t const slack = (t >> 33) + 1u;
            uint64_t const want = exact_ns(t, hz);
            uint64_t const got = a.ns_from(t);
            EXPECT_GE(got + slack, want) << "hz=" << hz << " t=" << t;
            EXPECT_LE(got, want + slack) << "hz=" << hz << " t=" << t;
        }
    }
}

TEST(ClkAnchor, a_reprice_keeps_now_and_prices_only_the_later_ticks_at_the_new_rate)
{
    for (uint32_t const from : RATES)
    {
        for (uint32_t const to : RATES)
        {
            arch_clk_anchor a = anchor_at(from);
            uint64_t const t0 = 0x23456789Aull;
            uint64_t const ns0 = a.ns_from(t0);
            a.reprice(t0, ns0, to);
            EXPECT_EQ(a.ns_from(t0), ns0) << from << "->" << to;
            uint64_t const later[] = {1u, to, 0x100000000ull, 0x1000000000000ull};
            for (uint64_t const k : later)
            {
                EXPECT_EQ(a.ns_from(t0 + k), ns0 + arch_clk_mul_q32(k, arch_clk_recip_q32(to)))
                    << from << "->" << to << " k=" << k;
            }
        }
    }
}

TEST(ClkAnchor, the_tick_count_wrapping_past_64_bits_keeps_now_continuous)
{
    arch_clk_anchor a = anchor_at(144000000u);
    uint64_t const edge = UINT64_MAX - 10u;
    uint64_t const ns0 = 5000000000ull;
    a.reprice(edge, ns0, 144000000u);
    uint64_t const m = arch_clk_recip_q32(144000000u);
    EXPECT_EQ(a.ns_from(UINT64_MAX), ns0 + arch_clk_mul_q32(10u, m));
    EXPECT_EQ(a.ns_from(0u), ns0 + arch_clk_mul_q32(11u, m));
    EXPECT_EQ(a.ns_from(1000000u), ns0 + arch_clk_mul_q32(1000011u, m));
    EXPECT_LT(a.ns_from(UINT64_MAX), a.ns_from(0u));
}

TEST(ClkAnchor, a_zero_rate_leaves_the_anchor_as_it_was)
{
    arch_clk_anchor fresh{};
    fresh.init(0u);
    EXPECT_EQ(fresh.mult_q32, 0u);
    EXPECT_EQ(fresh.ns_from(123456789u), 0u);

    arch_clk_anchor a = anchor_at(60000000u);
    a.reprice(1000u, 77u, 60000000u);
    arch_clk_anchor const kept = a;
    a.init(0u);
    a.reprice(5000u, 99u, 0u);
    EXPECT_EQ(a.base_ns, kept.base_ns);
    EXPECT_EQ(a.base_ticks, kept.base_ticks);
    EXPECT_EQ(a.mult_q32, kept.mult_q32);
}

// Never past the deadline. Short by a cycle, and by one more for each 2^32 ns of the delta: where
// the handler still finds nobody due, it arms the rest.
TEST(ClkAnchor, the_cycles_of_a_delta_are_never_more_than_exact)
{
    std::mt19937_64 rng(20270101u);
    for (uint32_t const hz : RATES)
    {
        uint64_t const rate = arch_clk_rate_q32(hz);
        uint64_t const range = (static_cast<uint64_t>(0xFFFFFFFFu) * KICKOS_NS_PER_SEC) / hz;
        for (int i = 0; i < 20000; i++)
        {
            uint64_t const ns = (rng() >> (rng() % 40u)) % range;
            uint64_t const exact = static_cast<uint64_t>(static_cast<unsigned __int128>(ns) * hz /
                                                         KICKOS_NS_PER_SEC);
            uint64_t const got = arch_clk_mul_q32(ns, rate);
            ASSERT_LE(got, exact) << "hz=" << hz << " ns=" << ns;
            ASSERT_LE(exact - got, 1u + (ns >> 32)) << "hz=" << hz << " ns=" << ns;
        }
    }
}
