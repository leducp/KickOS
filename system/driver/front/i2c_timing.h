// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The I2C-bus figures every engine of the I2C class sizes its clock from: NXP UM10204 Rev.7,
// sec.6.1, Table 11.

#ifndef KICKOS_SYSTEM_DRIVER_FRONT_I2C_TIMING_H
#define KICKOS_SYSTEM_DRIVER_FRONT_I2C_TIMING_H

#include <stdint.h>

namespace kickos::i2c::timing
{
    inline constexpr int64_t NS_PER_S = 1000000000;

    inline constexpr uint32_t STANDARD_MAX_HZ = 100000u;
    inline constexpr uint32_t FAST_MAX_HZ = 400000u;

    // SCL rise plus fall, at their maxima for Standard-mode, Fast-mode and Fast-mode Plus (tr and tf).
    inline constexpr int64_t EDGES_STANDARD_NS = 1300;
    inline constexpr int64_t EDGES_FAST_NS = 600;
    inline constexpr int64_t EDGES_FMP_NS = 240;

    // The shortest SCL low and high (tLOW and tHIGH).
    struct Scl
    {
        uint32_t low_ns;
        uint32_t high_ns;
    };

    // Those of the mode a rate of `hz` runs in.
    constexpr Scl scl_minima(uint32_t hz)
    {
        if (hz <= STANDARD_MAX_HZ)
        {
            return {4700u, 4000u};
        }
        if (hz <= FAST_MAX_HZ)
        {
            return {1300u, 600u};
        }
        return {500u, 260u};
    }

    // Counts of a clock of `clock_hz` that last `ns` at least.
    constexpr uint32_t counts_for(uint32_t clock_hz, uint32_t ns)
    {
        uint64_t const scaled = static_cast<uint64_t>(clock_hz) * ns + static_cast<uint64_t>(NS_PER_S - 1);
        return static_cast<uint32_t>(scaled / static_cast<uint64_t>(NS_PER_S));
    }

    // The longest one SCL period lasts for a device kos_i2c_device_open reported `hz` for, on a
    // bus whose edges are inside the specification: the counted period plus both edges.
    constexpr int64_t period_max_ns(uint32_t hz)
    {
        int64_t edges = EDGES_FMP_NS;
        if (hz <= STANDARD_MAX_HZ)
        {
            edges = EDGES_STANDARD_NS;
        }
        else if (hz <= FAST_MAX_HZ)
        {
            edges = EDGES_FAST_NS;
        }
        return NS_PER_S / static_cast<int64_t>(hz) + 1 + edges;
    }
}

#endif
