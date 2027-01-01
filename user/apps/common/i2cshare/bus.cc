// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A bus in software, which the shipped i2c program opens as the one of its board: two devices of eight
// registers each, one of which can hold the clock, or crash the program.

#include <kickos/driver/i2c.h>
#include <kickos/driver/i2c_calls.h>
#include <kickos/kos.h>
#include <kickos/sys/trap.h>

#include <stdint.h>

#include "i2cshare.h"

namespace
{
    constexpr uint8_t REGS = 8u;

    struct Device
    {
        uint16_t addr;
        uint8_t pointer;
        uint8_t regs[REGS];
    };

    Device g_devices[2];
    bool g_held;

    int32_t device_open(struct kos_i2c_device* d, struct kos_i2c_bus* b, struct kos_i2c_device_config const* cfg)
    {
        d->bus = b;
        d->hz = cfg->hz;
        d->addr = cfg->addr;
        d->mode = cfg->mode;
        return static_cast<int32_t>(cfg->hz);
    }

    int32_t transfer(struct kos_i2c_device* d, struct kos_bus_seg const* seg, uint8_t nseg, unsigned char* buf,
                     uint32_t len, kos_monotonic_t until, uint32_t* xferred)
    {
        if (g_held)
        {
            return -KOS_EBUSY;
        }
        Device* device = nullptr;
        for (Device& one : g_devices)
        {
            if (one.addr == d->addr)
            {
                device = &one;
            }
        }
        if (device == nullptr)
        {
            return -KOS_ENXIO;
        }
        if (buf[0] == i2cshare::CRASH)
        {
            KOS_TRAP_ILLEGAL();
        }
        if (buf[0] == i2cshare::MUTE)
        {
            g_held = true;
            kos_sleep_for(kos_ns(until.ns - kos_monotonic_now().ns));
            *xferred = 1u;
            return -KOS_ETIMEDOUT;
        }
        // The time it takes, in which the other client asks for the bus.
        kos_sleep_for(kos_ms(1));
        for (uint8_t i = 0u; i < nseg; i++)
        {
            for (uint16_t k = 0u; k < seg[i].len; k++)
            {
                if ((seg[i].flags & KOS_BUS_SEG_RD) != 0u)
                {
                    *buf = device->regs[device->pointer % REGS];
                    device->pointer++;
                }
                else if (k == 0u)
                {
                    device->pointer = *buf;
                }
                else
                {
                    device->regs[device->pointer % REGS] = *buf;
                    device->pointer++;
                }
                buf++;
            }
        }
        *xferred = len;
        return static_cast<int32_t>(len);
    }

    int32_t bus_close(struct kos_i2c_bus*)
    {
        return 0;
    }

    constexpr struct kos_i2c_calls SOFTWARE = {
        .served = false,
        .device_open = device_open,
        .transfer = transfer,
        .bus_close = bus_close,
    };
}

extern "C" int32_t kos_i2c_bus_open(struct kos_i2c_bus* b, char const*, struct kos_i2c_bus_config const*)
{
    // Not every build resets a program's globals at a restart.
    g_held = false;
    g_devices[0] = {i2cshare::MAIN_ADDR, 0u, {}};
    g_devices[1] = {i2cshare::PEER_ADDR, 0u, {}};
    *b = {};
    b->calls = &SOFTWARE;
    return 0;
}
