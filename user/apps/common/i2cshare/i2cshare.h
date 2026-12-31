// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What main, peer and the bus in software agree on, and the exchange both clients make.

#ifndef KICKOS_USER_APPS_COMMON_I2CSHARE_I2CSHARE_H
#define KICKOS_USER_APPS_COMMON_I2CSHARE_I2CSHARE_H

#include <kickos/driver/i2c.h>
#include <kickos/sys.h>
#include <kickos/sys/bus.h>
#include <kickos/sys/errno.h>

#include <stdint.h>

namespace i2cshare
{
    constexpr uint16_t MAIN_ADDR = 0x68u;
    constexpr uint16_t PEER_ADDR = 0x268u;
    constexpr uint32_t MAIN_HZ = 400000u;
    constexpr uint32_t PEER_HZ = 100000u;

    // Registers of main's device that stand for a device or a program gone wrong: it holds the clock, and
    // the program crashes.
    constexpr uint8_t MUTE = 0xF1u;
    constexpr uint8_t CRASH = 0xF2u;

    // What peer has seen so far.
    struct Tally
    {
        uint32_t good;
        uint32_t busy;   // told that a device holds the bus
        uint32_t failed; // any other failure
        uint32_t wrong;  // a byte that is not the one it wrote
        int32_t refused; // what its open of main's device answered
        int32_t rate;    // what the open of its own answered
    };

    inline kos_monotonic_t in_ms(int64_t ms)
    {
        return kos_after(kos_monotonic_now(), kos_ms(ms));
    }

    // The rate, or the refusal.
    inline int32_t open(struct kos_i2c_bus* bus, struct kos_i2c_device* device, uint16_t addr, uint32_t hz)
    {
        struct kos_i2c_device_config cfg = {};
        cfg.addr = addr;
        cfg.hz = hz;
        if (addr > 0x7Fu)
        {
            cfg.mode = KOS_BUS_ADDR_10BIT;
        }
        int32_t const rc = kos_i2c_device_open(device, bus, &cfg);
        if (rc != 0)
        {
            return rc;
        }
        return static_cast<int32_t>(device->hz);
    }

    // Writes `value` to `reg` and reads it back, with no other client's transfer in between. Returns the byte
    // read, or the failure.
    inline int32_t exchange(struct kos_i2c_device* device, uint8_t reg, uint8_t value, int64_t ms,
                            uint32_t* xferred)
    {
        struct kos_bus_seg const seg[3] = {
            {2u, KOS_BUS_SEG_STOP, 0u}, {1u, 0u, 0u}, {1u, KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP, 0u}};
        unsigned char buf[4] = {reg, value, reg, 0u};
        int32_t const rc = kos_i2c_transfer(device, seg, 3u, buf, sizeof(buf), in_ms(ms), xferred);
        if (rc < 0)
        {
            return rc;
        }
        return buf[3];
    }
}

#endif
