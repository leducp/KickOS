// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The opens of <kickos/driver/spi.h>, over the image's one engine (spi_engine.h). The build states
// KICKOS_CHIP_NAMESPACE, the namespace the chip's generated <board_devices.h> opens.

#include <kickos/driver/spi.h>

#include <kickos/driver/spi_calls.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "class_name.h"
#include "spi_engine.h"

#include <stdint.h>

namespace
{
    namespace engine = kickos::spi::engine;
    namespace board = KICKOS_CHIP_NAMESPACE::board;

    int32_t cs_find(struct kos_spi_bus const* b, char const* name, uint8_t* cs)
    {
        auto const row = static_cast<board::device const*>(b->board);
        for (uint32_t i = 0u; row != nullptr and i < row->chip_select_count; i++)
        {
            if (kickos::driver::board_text_equal(row->chip_selects[i].role, name))
            {
                *cs = static_cast<uint8_t>(i);
                return 0;
            }
        }
        return -KOS_ENOENT;
    }

    int32_t transfer(struct kos_spi_device* d, unsigned char const* tx, unsigned char* rx, uint32_t len,
                     kos_monotonic_t until)
    {
        bool const alone = d->bus->held == nullptr;
        if (alone)
        {
            int32_t const rc = engine::select(d);
            if (rc != 0)
            {
                return rc;
            }
        }
        int32_t const rc = engine::clock(d, tx, rx, len, until, alone);
        if (alone or rc != 0)
        {
            engine::release(d);
        }
        return rc;
    }

    int32_t begin(struct kos_spi_device* d, kos_monotonic_t until)
    {
        // The select can wait for frames an earlier transfer left in the controller, past `until`.
        int32_t const rc = engine::select(d);
        if (rc == 0 and until.ns <= kos_monotonic_now().ns)
        {
            engine::release(d);
            return -KOS_ETIMEDOUT;
        }
        return rc;
    }

    int32_t end(struct kos_spi_device* d, kos_monotonic_t until)
    {
        engine::release(d);
        if (until.ns <= kos_monotonic_now().ns)
        {
            return -KOS_ETIMEDOUT;
        }
        return 0;
    }

    constexpr struct kos_spi_calls ENGINE = {
        .served = false,
        .device_open = engine::device_open,
        .cs_find = cs_find,
        .transfer = transfer,
        .begin = begin,
        .end = end,
        .bus_close = engine::bus_close,
    };
}

extern "C"
{

int32_t kos_spi_bus_open(struct kos_spi_bus* b, char const* name, struct kos_spi_bus_config const* cfg)
{
    if (b == nullptr or name == nullptr)
    {
        return -KOS_EINVAL;
    }
    *b = {};
    kickos::driver::front::Named bus;
    int32_t const found = kickos::driver::front::resolve("/dev/spi", name, &bus);
    if (found != 0)
    {
        return found;
    }
    return kos_spi_bus_open_window(b, bus.window, bus.device, cfg);
}

int32_t kos_spi_bus_open_window(struct kos_spi_bus* b, uint32_t window, char const* device,
                                struct kos_spi_bus_config const* cfg)
{
    if (b == nullptr)
    {
        return -KOS_EINVAL;
    }
    *b = {};
    struct kos_spi_bus_config used = {};
    if (cfg != nullptr)
    {
        used = *cfg;
    }
    int32_t const armed = kickos::driver::front::event_arm(used.event, device, &used.event);
    if (armed != 0)
    {
        return armed;
    }
    int32_t const rc = engine::bus_open_window(b, window, device, &used);
    if (rc == 0)
    {
        b->calls = &ENGINE;
    }
    return rc;
}

}
