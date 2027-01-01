// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What an open I2C bus runs its calls on: the chip's engine, stored by an open
// (system/driver/front/i2c_front.cc), or the messages to a service, stored by a connect
// (user/src/i2c_connect.cc). user/src/i2c_calls.cc checks the arguments, so each function is reached with
// an open bus, and `transfer` with a request kos_i2c_transfer_check passed, a deadline to come and a count of
// 0. `device_open` checks its own config, for what an engine cannot express is the engine's to say.

#ifndef KICKOS_DRIVER_I2C_CALLS_H
#define KICKOS_DRIVER_I2C_CALLS_H

#include <kickos/driver/i2c.h>
#include <kickos/sys.h>

#include <stdint.h>

namespace kickos::i2c
{
    // Whether a served bus refuses the deadline `until`, which its service checks too: a client is free to
    // send what it likes.
    inline bool served_deadline_too_far(kos_monotonic_t until)
    {
        return until.ns > kos_monotonic_now().ns + static_cast<int64_t>(KOS_I2C_SERVED_DEADLINE_MAX_MS) * 1000000;
    }
}

struct kos_i2c_calls
{
    bool served; // the limits of a served bus hold
    int32_t (*device_open)(struct kos_i2c_device* d, struct kos_i2c_bus* b,
                           struct kos_i2c_device_config const* cfg);
    int32_t (*transfer)(struct kos_i2c_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                        unsigned char* buf, uint32_t len, kos_monotonic_t until, uint32_t* xferred);
    int32_t (*bus_close)(struct kos_i2c_bus* b);
};

#endif
