// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI service over an engine in software and one device. The device answers what it saw: its clock's
// rate, and how many bytes came since its chip select fell. Four commands stand for a slow clock, for a
// controller that stops and for a bug in the driver, inside a transfer or between two. A second thread has
// that last one.

#include <kickos/driver/declared/spihold_bus.h>
#include <kickos/driver/spi.h>
#include <kickos/driver/spi_calls.h>
#include <kickos/kos.h>
#include <kickos/sys/atomic.h>
#include <kickos/sys/bytes.h>
#include <kickos/sys/driver_service.h>
#include <kickos/sys/spi_service.h>

#include "spihold.h"

namespace drv = kickos::driver;
namespace spi = kickos::spi;

namespace
{
    uint32_t g_seen = 0u; // bytes since the chip select fell
    kickos::Atomic<uint32_t, kickos::Order::ACQUIRE | kickos::Order::RELEASE> g_doomed;

    int32_t device_open(struct kos_spi_device* d, struct kos_spi_bus* b, struct kos_spi_device_config const* cfg)
    {
        *d = {};
        d->bus = b;
        d->hz = cfg->hz;
        d->cs = cfg->cs;
        return static_cast<int32_t>(cfg->hz);
    }

    int32_t transfer(struct kos_spi_device* d, struct kos_bus_seg const*, uint8_t, unsigned char* buf,
                     uint32_t len)
    {
        if (d->bus->held == nullptr)
        {
            g_seen = 0u;
        }
        if (buf[0] == spihold::STALL)
        {
            return -KOS_EIO;
        }
        if (buf[0] == spihold::LONG)
        {
            kos_sleep_for(kos_ms(spihold::LONG_MS));
        }
        if (buf[0] == spihold::CRASH)
        {
            drv::trap();
        }
        if (buf[0] == spihold::DOOM)
        {
            g_doomed.store(1u);
        }
        g_seen += len;
        struct spihold::Answer const answer = {d->hz, g_seen};
        if (len >= sizeof(answer))
        {
            mem_copy(buf, &answer, sizeof(answer));
        }
        return static_cast<int32_t>(len);
    }

    int32_t begin(struct kos_spi_device* d, kos_monotonic_t)
    {
        if (d->hz == spihold::SLOW_HZ)
        {
            kos_sleep_for(kos_ms(spihold::ENGINE_BEGIN_MS));
        }
        g_seen = 0u;
        return 0;
    }

    int32_t end(struct kos_spi_device*, kos_monotonic_t until)
    {
        if (until.ns <= kos_monotonic_now().ns)
        {
            return -KOS_ETIMEDOUT;
        }
        return 0;
    }

    int32_t bus_close(struct kos_spi_bus*)
    {
        return 0;
    }

    constexpr struct kos_spi_calls SOFTWARE = {
        .device_open = device_open,
        .transfer = transfer,
        .begin = begin,
        .end = end,
        .bus_close = bus_close,
    };

    void bus_thread(void*)
    {
        struct kos_spi_bus bus = {};
        bus.calls = &SOFTWARE;
        (void)spi::serve_loop(&bus);
        drv::trap();
    }

    void doom_thread(void*)
    {
        while (g_doomed.load() == 0u)
        {
            kos_sleep_for(kos_ms(5));
        }
        drv::trap();
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;
}

extern "C" int spihold_bus_start(struct kos_driver_start const* start)
{
    return drv::bring_up<k_desc>(start);
}
