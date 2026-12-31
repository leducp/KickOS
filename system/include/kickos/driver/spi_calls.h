// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What an open SPI bus runs its calls on: the chip's engine, stored by an open
// (system/driver/front/spi_front.cc), or the messages to a service, stored by a connect
// (user/src/spi_connect.cc). user/src/spi_calls.cc keeps the state of a transaction and checks the
// arguments, so each function is reached with an open bus, a good length and a deadline to come, and, for
// `device_open`, `cs_find` and `bus_close`, with no transaction open. `bus_close` leaves the handle to its
// caller, which clears it on 0.

#ifndef KICKOS_DRIVER_SPI_CALLS_H
#define KICKOS_DRIVER_SPI_CALLS_H

#include <kickos/driver/spi.h>
#include <kickos/sys.h>

#include <stdint.h>

namespace kickos::spi
{
    // Whether a served bus refuses the deadline `until`, which its service checks too: a client is free to
    // send what it likes.
    inline bool served_deadline_too_far(kos_monotonic_t until)
    {
        return until.ns > kos_monotonic_now().ns + static_cast<int64_t>(KOS_SPI_SERVED_DEADLINE_MAX_MS) * 1000000;
    }
}

struct kos_spi_calls
{
    bool served; // the limits of a served bus hold
    int32_t (*device_open)(struct kos_spi_device* d, struct kos_spi_bus* b,
                           struct kos_spi_device_config const* cfg);
    // `*cs` is written on 0 alone.
    int32_t (*cs_find)(struct kos_spi_bus const* b, char const* name, uint8_t* cs);
    // 0, or the refusal. In a transaction where `d->bus->held` is set, and one that failed has then released the
    // chip select and the bus. One of `tx` and `rx` may be null.
    int32_t (*transfer)(struct kos_spi_device* d, unsigned char const* tx, unsigned char* rx, uint32_t len,
                        kos_monotonic_t until);
    int32_t (*begin)(struct kos_spi_device* d, kos_monotonic_t until);
    // The release of a transaction no failure ended: 0, or -KOS_ETIMEDOUT past `until`, its deadline.
    int32_t (*end)(struct kos_spi_device* d, kos_monotonic_t until);
    int32_t (*bus_close)(struct kos_spi_bus* b);
};

#endif
