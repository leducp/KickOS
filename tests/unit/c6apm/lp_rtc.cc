// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The LP node's RTC count, clock and one-shot target (arch/riscv/chip/esp32c6/lp_rtc_arm.h,
// chip_esp32c6_lp.cc). The count is
// read over a fake latch the timer interrupt re-latches, and the target over a fake count that
// moves while the target is written: whatever target is asked for, the one left armed is above
// the count read after its write, so the count still reaches it.

#include "arch/riscv/chip/esp32c6/lp_rtc_arm.h"

#include <kickos/arch/clk_q32.h>

#include <gtest/gtest.h>

#include <stdint.h>

#include <vector>

namespace
{
    namespace lp_rtc = kickos::esp32c6::lp_rtc;

    struct Rtc
    {
        uint64_t count;
        uint64_t per_write; // ticks the count moves while a target is written
        std::vector<uint64_t> written;
    };

    // The timer interrupt is raised after access `raise_after` (the latch is access 0) and taken at
    // the first access or unmask that finds it unmasked; its handler reads the clock, which moves
    // the count by `step` and re-latches it.
    struct Latch
    {
        uint64_t count;
        uint64_t step;
        int raise_after;
        uint64_t latched = 0;
        int accesses = 0;
        bool masked = false;
        bool pending = false;

        void take()
        {
            if (pending and not masked)
            {
                pending = false;
                count = count + step;
                latched = count;
            }
        }
        void accessed()
        {
            if (accesses == raise_after)
            {
                pending = true;
            }
            accesses++;
            take();
        }
        bool mask()
        {
            bool const was = masked;
            masked = true;
            return was;
        }
        void unmask(bool was)
        {
            masked = was;
            take();
        }
        void latch()
        {
            latched = count;
            accessed();
        }
        uint32_t low()
        {
            uint32_t const v = static_cast<uint32_t>(latched);
            accessed();
            return v;
        }
        uint32_t high()
        {
            uint32_t const v = static_cast<uint32_t>(latched >> 32);
            accessed();
            return v;
        }
    };

    uint64_t armed(Rtc& rtc, uint64_t target)
    {
        return lp_rtc::arm(
            target,
            [&rtc](uint64_t t) {
                rtc.written.push_back(t);
                rtc.count = rtc.count + rtc.per_write;
            },
            [&rtc]() { return rtc.count; });
    }
}

TEST(C6LpRtc, ATargetAheadOfTheCountIsWrittenOnce)
{
    Rtc rtc = {1000u, 1u, {}};
    EXPECT_EQ(armed(rtc, 1010u), 1010u);
    EXPECT_EQ(rtc.written, (std::vector<uint64_t>{1010u}));
}

TEST(C6LpRtc, ATargetTheCountPassedWhileItWasWrittenIsMovedPastIt)
{
    Rtc rtc = {1000u, 3u, {}};
    uint64_t const target = armed(rtc, 1002u);
    EXPECT_GT(target, rtc.count) << "the target left armed is behind the count";
    EXPECT_EQ(rtc.written.back(), target);
    EXPECT_GT(rtc.written.size(), 1u);
}

TEST(C6LpRtc, ATargetAlreadyBehindTheCountIsMovedPastIt)
{
    for (uint64_t per_write : {0u, 1u, 2u, 7u})
    {
        Rtc rtc = {5000u, per_write, {}};
        uint64_t const target = armed(rtc, 4000u);
        EXPECT_GT(target, rtc.count) << per_write;
        EXPECT_EQ(rtc.written.back(), target) << per_write;
    }
}

TEST(C6LpRtc, AnInterruptReadingTheClockNeverSplitsTheCountAcrossTwoLatches)
{
    // The low word wraps between the two latches.
    uint64_t const before = 0x1FFFFFFF0ull;
    uint64_t const step = 0x20u;
    for (int raise_after : {0, 1, 2})
    {
        Latch rtc = {before, step, raise_after};
        uint64_t const got = lp_rtc::count(rtc);
        EXPECT_TRUE(got == before or got == before + step)
            << "raised after access " << raise_after << ": 0x" << std::hex << got;
        EXPECT_FALSE(rtc.pending) << raise_after;
    }
}

// The rates HP admits, and counts up to 2^48 ticks, the LP RTC counter's whole width.
TEST(C6LpRtc, TheClockReciprocalKeepsTheExactRateAtEveryRateHpAdmits)
{
    for (uint32_t hz : {16000u, 32768u, 136000u, 272000u})
    {
        uint64_t const mult = kickos::arch_clk_recip_q32(hz);
        for (uint64_t ticks = 1u; ticks <= (1ull << 48); ticks = ticks * 3u + 1u)
        {
            unsigned __int128 const exact = static_cast<unsigned __int128>(ticks) * 1000000000u / hz;
            uint64_t const got = kickos::arch_clk_mul_q32(ticks, mult);
            uint64_t diff = static_cast<uint64_t>(exact) - got;
            if (got > exact)
            {
                diff = got - static_cast<uint64_t>(exact);
            }
            EXPECT_LE(diff, (ticks >> 33) + 2u) << hz << " Hz, " << ticks << " ticks";
        }
    }
}

TEST(C6LpRtc, ADeadlineBecomesItsExactTickOrTheOneBefore)
{
    for (uint32_t hz : {16000u, 32768u, 136000u, 272000u})
    {
        uint64_t const mult = lp_rtc::ticks_per_ns_q64(hz);
        uint64_t const end = (1ull << 40) * (1000000000ull / 16000u);
        for (uint64_t ns = 1u; ns <= end; ns = ns * 3u + 7u)
        {
            uint64_t const exact = static_cast<uint64_t>(static_cast<unsigned __int128>(ns) * hz / 1000000000u);
            uint64_t const got = lp_rtc::ticks_of(ns, mult);
            EXPECT_TRUE(got == exact or got + 1u == exact) << hz << " Hz, " << ns << " ns: " << got
                                                            << " against " << exact;
        }
    }
}
