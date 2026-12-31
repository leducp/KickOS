// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The open of <kickos/driver/i2c.h>, over the image's one engine, which <i2c_engine.h> of the chip's
// folder names kickos::i2c::engine.

#include <kickos/driver/i2c.h>

#include <kickos/driver/i2c_calls.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "class_name.h"

#include <i2c_engine.h>

#include <stdint.h>

namespace
{
    namespace engine = kickos::i2c::engine;

    int32_t device_open(struct kos_i2c_device* d, struct kos_i2c_bus* b,
                        struct kos_i2c_device_config const* cfg)
    {
        int32_t const bad = kos_i2c_device_cfg_check(cfg, engine::ENGINE);
        if (bad != 0)
        {
            return bad;
        }
        int32_t const rate = engine::device_open(d, b, cfg);
        if (rate == 0)
        {
            return -KOS_ENOTSUP;
        }
        return rate;
    }

    constexpr struct kos_i2c_calls ENGINE = {
        .device_open = device_open,
        .transfer = engine::transfer,
        .bus_close = engine::bus_close,
    };
}

extern "C" int32_t kos_i2c_bus_open(struct kos_i2c_bus* b, char const* name, struct kos_i2c_bus_config const* cfg)
{
    if (b == nullptr)
    {
        return -KOS_EINVAL;
    }
    *b = {};
    if (name == nullptr or cfg == nullptr)
    {
        return -KOS_EINVAL;
    }
    kickos::driver::front::Named bus;
    int32_t const found = kickos::driver::front::resolve("/dev/i2c", name, &bus);
    if (found != 0)
    {
        return found;
    }
    // The first wait forgets what an edge line raised before it, so it comes ahead of the open.
    if (cfg->events != 0u)
    {
        int const armed = kos_notify_wait(cfg->notify, cfg->events, KOS_POLL, nullptr);
        if (armed != 0 and armed != -KOS_EAGAIN)
        {
            return armed;
        }
    }
    int32_t const rc = engine::bus_open_window(b, bus.window, bus.device, cfg);
    if (rc != 0)
    {
        *b = {};
        return rc;
    }
    b->calls = &ENGINE;
    return 0;
}
