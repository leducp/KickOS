// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// An engine in software and its one device, which the shipped spi program opens as the bus of its board. The
// device answers what it saw: its clock's rate, and how many bytes came since its chip select fell. Four
// commands stand for a slow clock, for a controller that stops and for a bug in the program, inside a transfer
// or between two. A second thread has that last one.

#include <kickos/driver/spi.h>
#include <kickos/driver/spi_calls.h>
#include <kickos/kos.h>
#include <kickos/sys/atomic.h>
#include <kickos/sys/bytes.h>
#include <kickos/sys/trap.h>

#include "spihold.h"

#include <string.h>

namespace
{
    constexpr uint8_t PRIO = 6; // the program's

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

    // Two chip selects, of which the composition gives its clients the first.
    int32_t cs_find(struct kos_spi_bus const*, char const* name, uint8_t* cs)
    {
        if (strcmp(name, "given") == 0)
        {
            *cs = KOS_SPI_CS_NONE;
            return 0;
        }
        if (strcmp(name, "kept") == 0)
        {
            *cs = 0u;
            return 0;
        }
        return -KOS_ENOENT;
    }

    int32_t transfer(struct kos_spi_device* d, unsigned char const* tx, unsigned char* rx, uint32_t len,
                     kos_monotonic_t until)
    {
        if (d->bus->held == nullptr)
        {
            g_seen = 0u;
        }
        if (tx[0] == spihold::STALL)
        {
            return -KOS_EIO;
        }
        if (tx[0] == spihold::LONG)
        {
            kos_monotonic_t const end = kos_after(kos_monotonic_now(), kos_ms(spihold::LONG_MS));
            if (until.ns < end.ns)
            {
                kos_sleep_until(until);
                return -KOS_ETIMEDOUT;
            }
            kos_sleep_until(end);
        }
        if (tx[0] == spihold::CRASH)
        {
            KOS_TRAP_ILLEGAL();
        }
        if (tx[0] == spihold::DOOM)
        {
            g_doomed.store(1u);
        }
        g_seen += len;
        struct spihold::Answer const answer = {d->hz, g_seen};
        if (len >= sizeof(answer))
        {
            mem_copy(rx, &answer, sizeof(answer));
        }
        return 0;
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
        .served = false,
        .device_open = device_open,
        .cs_find = cs_find,
        .transfer = transfer,
        .begin = begin,
        .end = end,
        .bus_close = bus_close,
    };

    void doom_thread(void*)
    {
        while (g_doomed.load() == 0u)
        {
            kos_sleep_for(kos_ms(5));
        }
        KOS_TRAP_ILLEGAL();
    }
}

extern "C" int32_t kos_spi_bus_open(struct kos_spi_bus* b, char const*, struct kos_spi_bus_config const*)
{
    *b = {};
    // Not every build resets a program's globals at a restart.
    g_doomed.store(0u);
    if (not kos::thread::create(doom_thread, nullptr, "doom", PRIO).valid())
    {
        return -KOS_EAGAIN;
    }
    b->calls = &SOFTWARE;
    return 0;
}
