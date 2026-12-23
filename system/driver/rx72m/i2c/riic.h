// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RX72M RIICa engine of the I2C class <kickos/driver/i2c.h>. RX72M Group User's Manual:
// Hardware (R01UH0804EJ0120, Rev.1.20) sec.43.

#ifndef KICKOS_DRIVER_RX72M_RIIC_H
#define KICKOS_DRIVER_RX72M_RIIC_H

#include <kickos/driver/i2c.h>

#include <stdint.h>

namespace kickos::i2c::riic
{
    inline constexpr uint32_t ENGINE = KOS_I2C_ENGINE_ADDR_10BIT;

    // kos_i2c_bus_config.irq, in the order the chip lists a channel's lines (Table 43.6).
    enum line : unsigned
    {
        LINE_RXI = 0u,
        LINE_TXI = 1u,
        LINE_TEI = 2u,
        LINE_EEI = 3u,
        LINE_COUNT = 4u
    };

    // The fastest rate this engine programs: Fast-mode Plus on RIIC0, the one channel with
    // ICFER.FMPE and the pins that sink its current (sec.43.2.6 Note 1; Table 65.5, P12 and
    // P13), and Fast-mode on the others.
    inline constexpr uint32_t CEILING_HZ = 400000u;
    inline constexpr uint32_t CEILING_FMP_HZ = 1000000u;

    // The line recovery's profile, and the waiting one kos_i2c_bus_open does at most: in SCL
    // periods of that profile and in time. A peripheral clock whose profile would pass
    // OPEN_WAIT_NS is -KOS_ENOTSUP.
    inline constexpr uint32_t RECOVERY_HZ = 100000u;
    inline constexpr uint32_t OPEN_WAIT_PERIODS = 38u;
    inline constexpr int64_t OPEN_WAIT_NS = 400000;

    // SCL periods one kos_i2c_transfer runs past `until` at most, each as period_max_ns has it.
    inline constexpr uint32_t CLEANUP_PERIODS = 22u;

    // SCL rise plus fall, at their maxima for Standard-mode, Fast-mode and Fast-mode Plus (NXP
    // UM10204 Rev.7 sec.6.1, Table 11, tr and tf).
    inline constexpr int64_t EDGES_STANDARD_NS = 1300;
    inline constexpr int64_t EDGES_FAST_NS = 600;
    inline constexpr int64_t EDGES_FMP_NS = 240;
    inline constexpr uint32_t STANDARD_MAX_HZ = 100000u;
    inline constexpr uint32_t FAST_MAX_HZ = 400000u;

    // The longest one SCL period lasts for a device kos_i2c_device_open reported `hz` for, on a
    // bus whose edges are inside the I2C-bus specification: the counted period plus both edges
    // (sec.43.2.14).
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
        return 1000000000 / static_cast<int64_t>(hz) + 1 + edges;
    }

    constexpr int64_t cleanup_ns(uint32_t hz)
    {
        return static_cast<int64_t>(CLEANUP_PERIODS) * period_max_ns(hz);
    }

    int32_t bus_open_window(struct kos_i2c_bus* b, uint32_t window, char const* device,
                            struct kos_i2c_bus_config const* cfg);
    int32_t device_open(struct kos_i2c_device* d, struct kos_i2c_bus* b,
                        struct kos_i2c_device_config const* cfg);
    int32_t transfer(struct kos_i2c_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                     unsigned char* buf, uint32_t len, kos_monotonic_t until, uint32_t* xferred);
    int32_t bus_close(struct kos_i2c_bus* b);
}

#endif
