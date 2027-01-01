// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_USER_APPS_COMMON_SPIHOLD_SPIHOLD_H
#define KICKOS_USER_APPS_COMMON_SPIHOLD_SPIHOLD_H

#include <kickos/apps/given.h>
#include <kickos/driver/spi.h>
#include <kickos/sys.h>
#include <kickos/sys/bus.h>
#include <kickos/sys/errno.h>

#include <stdint.h>

namespace spihold
{
    constexpr int64_t MS = 1000000;
    constexpr char BUS[] = "/svc/spi";
    constexpr uint32_t MAIN_HZ = 1000000u;
    constexpr uint32_t RIVAL_HZ = 400000u;
    // The rate of a device the engine takes ENGINE_BEGIN_MS to begin a transaction on.
    constexpr uint32_t SLOW_HZ = 7u;
    constexpr int64_t ENGINE_BEGIN_MS = 80;

    // First bytes the engine takes as a command: fail the transfer, end the driver at once, end it once the
    // transfer is answered, and take LONG_MS for the transfer.
    constexpr uint8_t STALL = 0xF1u;
    constexpr uint8_t CRASH = 0xF2u;
    constexpr uint8_t DOOM = 0xF3u;
    constexpr uint8_t LONG = 0xF4u;
    constexpr int64_t LONG_MS = 120;

    // What the device answers a transfer.
    struct Answer
    {
        uint32_t hz;   // the clock it saw
        uint32_t seen; // the bytes since its chip select fell, this transfer's included
    };

    // How long the victim takes the bus for before it dies.
    constexpr int64_t VICTIM_MS = 200;

    // What main calls the victim for. It answers an Outcome and, for the first three, dies.
    enum Fate : uint32_t
    {
        HOLDING = 1, // inside its transaction, between two transfers
        QUEUED,      // with a transfer in the queue of the hold endpoint, its service having died and restarted
        BEGINNING,   // with its begin in the service's hands. It answers before it begins
        LIVING       // begin, one transfer, end: when it had the bus
    };

    // What main has the rival do. Each but RESULT is a send, which the rival takes and then runs.
    enum Order : uint32_t
    {
        TAKE = 1,  // begin, one transfer, end
        KEEP,      // begin, one transfer, KEEP_MS with the bus held, another, end
        ALONE,     // one transfer with no begin
        INTRUDE,   // a transfer on the hold endpoint without a begin
        RESULT     // a call: what the last one answered, and when it was over
    };

    constexpr int64_t KEEP_MS = 100;

    struct Outcome
    {
        int32_t rc;
        int64_t at;
    };

    inline kos_monotonic_t in_ms(int64_t ms)
    {
        return kos_after(kos_monotonic_now(), kos_ms(ms));
    }

    // The rate, or the refusal.
    inline int32_t open(struct kos_spi_bus* bus, struct kos_spi_device* device, uint32_t hz)
    {
        struct kos_spi_device_config cfg = {};
        cfg.hz = hz;
        cfg.cs = KOS_SPI_CS_NONE;
        if (bus->calls == nullptr)
        {
            int32_t const rc = kos_spi_bus_connect(bus, BUS);
            if (rc != 0)
            {
                return rc;
            }
        }
        int32_t const rc = kos_spi_device_open(device, bus, &cfg);
        if (rc != 0)
        {
            return rc;
        }
        return static_cast<int32_t>(device->hz);
    }

    // The bytes the device has seen since its chip select fell, once it was clocked at the rate of `device`, or
    // the refusal.
    inline int32_t transfer(struct kos_spi_device* device, uint8_t first, kos_monotonic_t until)
    {
        union
        {
            uint8_t bytes[sizeof(struct Answer)];
            struct Answer answer;
        } buf = {};
        buf.bytes[0] = first;
        int32_t const rc = kos_spi_transfer(device, buf.bytes, buf.bytes, sizeof(buf), until);
        if (rc != 0)
        {
            return rc;
        }
        if (buf.answer.hz != device->hz)
        {
            return -KOS_EIO;
        }
        return static_cast<int32_t>(buf.answer.seen);
    }

    inline int32_t transfer(struct kos_spi_device* device, uint8_t first = 0u)
    {
        return transfer(device, first, in_ms(900));
    }

    // Takes one message, a send or a call, whose reply address goes in `reply`: its length, or -KOS_E*.
    inline int32_t take(char const* path, uint32_t* order, kos_reply_t* reply)
    {
        struct kos_recv r = {};
        r.until = KOS_NEVER;
        r.ep = kickos::apps::served(path);
        int const rc = kos_recv(order, sizeof(*order), &r);
        *reply = r.reply_to;
        if (rc != 0)
        {
            return rc;
        }
        return static_cast<int32_t>(r.len);
    }
}

#endif
