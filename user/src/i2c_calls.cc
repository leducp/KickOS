// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The calls of <kickos/driver/i2c.h> on an open bus. A TU of its own, so that a program carries an
// engine or the messages to a service only where it names the open or the connect that stores them.

#include <kickos/driver/i2c_calls.h>

#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/request.h> // kos_deadline_too_far

#include <stdint.h>

extern "C"
{

int32_t kos_i2c_device_open(struct kos_i2c_device* d, struct kos_i2c_bus* b,
                            struct kos_i2c_device_config const* cfg)
{
    if (d == nullptr)
    {
        return -KOS_EINVAL;
    }
    *d = {};
    if (b == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (b->calls == nullptr)
    {
        return -KOS_EBADF;
    }
    int32_t const rate = b->calls->device_open(d, b, cfg);
    if (rate < 0)
    {
        *d = {};
        return rate;
    }
    return 0;
}

int32_t kos_i2c_transfer(struct kos_i2c_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                         unsigned char* buf, uint32_t len, kos_monotonic_t until, uint32_t* xferred)
{
    int32_t const bad = kos_i2c_transfer_check(d, seg, nseg, buf, len, xferred);
    if (bad != 0)
    {
        return bad;
    }
    struct kos_i2c_calls const* const calls = d->bus->calls;
    if (calls->served and len > static_cast<uint32_t>(KOS_I2C_SERVED_LEN_MAX))
    {
        return -KOS_EMSGSIZE;
    }
    if (calls->served and kos_deadline_too_far(until, KOS_I2C_SERVED_DEADLINE_MAX_MS) != 0)
    {
        return -KOS_EINVAL;
    }
    if (until.ns <= kos_monotonic_now().ns)
    {
        return -KOS_ETIMEDOUT;
    }
    return calls->transfer(d, seg, nseg, buf, len, until, xferred);
}

int32_t kos_i2c_bus_close(struct kos_i2c_bus* b)
{
    if (b == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (b->calls == nullptr)
    {
        return 0;
    }
    int32_t const rc = b->calls->bus_close(b);
    *b = {};
    return rc;
}

}
