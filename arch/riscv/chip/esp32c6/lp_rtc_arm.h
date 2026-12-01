// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The LP node's RTC count, its deadline conversion and its one-shot timer target. The TRM says
// only that the timer interrupt fires when the count reaches the target (p.431): a target the
// count has already passed may never fire.

#ifndef KICKOS_ARCH_RISCV_CHIP_ESP32C6_LP_RTC_ARM_H
#define KICKOS_ARCH_RISCV_CHIP_ESP32C6_LP_RTC_ARM_H

#include <stdint.h>

#include "mtime_conv.h"

namespace kickos::esp32c6::lp_rtc
{
    // floor(hz * 2^64 / 1e9), ticks per ns in Q0.64 for an hz below 1 GHz.
    inline uint64_t ticks_per_ns_q64(uint32_t hz)
    {
        constexpr uint64_t NS_PER_SEC = 1000000000ull;
        uint64_t const high = static_cast<uint64_t>(hz) << 32;
        return ((high / NS_PER_SEC) << 32) + (((high % NS_PER_SEC) << 32) / NS_PER_SEC);
    }

    // floor(ns * hz / 1e9) or one below it.
    inline uint64_t ticks_of(uint64_t ns, uint64_t ticks_per_ns)
    {
        return mtime_umulh64(ns, ticks_per_ns);
    }

    // The 48-bit count, latched and read as two words. Masked throughout: the timer interrupt's
    // own read re-latches, and one landing between the words pairs two latches.
    template <typename Rtc>
    inline uint64_t count(Rtc& rtc)
    {
        auto const state = rtc.mask();
        rtc.latch();
        uint32_t const lo = rtc.low();
        uint32_t const hi = rtc.high() & 0xFFFFu;
        rtc.unmask(state);
        return (static_cast<uint64_t>(hi) << 32) | lo;
    }

    // The target armed: moved past the count by a doubling margin until now(), read after the
    // write(), is below it.
    template <typename Write, typename Now>
    inline uint64_t arm(uint64_t target, Write write, Now now)
    {
        uint64_t margin = 1u;
        while (true)
        {
            write(target);
            uint64_t const count = now();
            if (count < target)
            {
                return target;
            }
            target = count + margin;
            margin = margin * 2u;
        }
    }
}

#endif
