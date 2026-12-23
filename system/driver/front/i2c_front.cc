// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The front of the I2C class <kickos/driver/i2c.h>: its C names over the chip's one engine,
// which <i2c_engine.h> of the chip's folder names kickos::i2c::engine.

#include <kickos/driver/i2c.h>

#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <i2c_engine.h>

#include <stdint.h>

namespace
{
    namespace engine = kickos::i2c::engine;

    constexpr char CLASS_PREFIX[] = "/dev/i2c";

    void close_handle(struct kos_i2c_bus* b)
    {
        *b = {};
        b->ep = KOS_CAP_NONE;
    }

    bool starts_with(char const* name, char const* prefix)
    {
        while (*prefix != '\0')
        {
            if (*name != *prefix)
            {
                return false;
            }
            name++;
            prefix++;
        }
        return true;
    }
}

extern "C"
{

int32_t kos_i2c_bus_open(struct kos_i2c_bus* b, char const* name, struct kos_i2c_bus_config const* cfg)
{
    if (b == nullptr)
    {
        return -KOS_EINVAL;
    }
    close_handle(b);
    int32_t const bad = kos_i2c_bus_cfg_check(name, cfg);
    if (bad != 0)
    {
        return bad;
    }
    if (not starts_with(name, CLASS_PREFIX))
    {
        return -KOS_ENOENT;
    }
    int32_t const rc = engine::bus_open(b, name, cfg);
    if (rc != 0)
    {
        close_handle(b);
    }
    return rc;
}

int32_t kos_i2c_device_open(struct kos_i2c_device* d, struct kos_i2c_bus* b,
                            struct kos_i2c_device_config const* cfg)
{
    if (d == nullptr)
    {
        return -KOS_EINVAL;
    }
    *d = {};
    int32_t const bad = kos_i2c_device_cfg_check(cfg, engine::ENGINE);
    if (bad != 0)
    {
        return bad;
    }
    if (b == nullptr or b->base == 0u)
    {
        return -KOS_EINVAL;
    }
    int32_t const rate = engine::device_open(d, b, cfg);
    if (rate <= 0)
    {
        *d = {};
        if (rate == 0)
        {
            return -KOS_ENOTSUP;
        }
    }
    return rate;
}

int32_t kos_i2c_transfer(struct kos_i2c_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                         unsigned char* buf, uint32_t len, kos_monotonic_t until, uint32_t* xferred)
{
    int32_t const bad = kos_i2c_transfer_check(d, seg, nseg, buf, len, until, kos_monotonic_now(),
                                               xferred);
    if (bad != 0)
    {
        return bad;
    }
    return engine::transfer(d, seg, nseg, buf, len, until, xferred);
}

int32_t kos_i2c_bus_close(struct kos_i2c_bus* b)
{
    if (b == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (b->base == 0u)
    {
        return 0;
    }
    int32_t const rc = engine::bus_close(b);
    close_handle(b);
    return rc;
}
}
