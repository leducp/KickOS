// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What an open SPI bus runs its calls on: the chip's engine, stored by an open
// (system/driver/front/spi_open.cc), or the messages to a service, stored by a connect
// (user/src/spi_connect.cc). user/src/spi_calls.cc keeps the state of a transaction and checks the
// arguments, so each function is reached with an open bus, segments and a deadline that are good, and, for
// `device_open` and `bus_close`, with no transaction open. `bus_close` leaves the handle to its caller,
// which clears it on 0.

#ifndef KICKOS_DRIVER_SPI_CALLS_H
#define KICKOS_DRIVER_SPI_CALLS_H

#include <kickos/driver/spi.h>

#include <stdint.h>

struct kos_spi_calls
{
    int32_t (*device_open)(struct kos_spi_device* d, struct kos_spi_bus* b,
                           struct kos_spi_device_config const* cfg);
    // In a transaction where `d->bus->held` is set, and one that failed has then released the chip select
    // and the bus.
    int32_t (*transfer)(struct kos_spi_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                        unsigned char* buf, uint32_t len, kos_monotonic_t until);
    int32_t (*begin)(struct kos_spi_device* d, kos_monotonic_t until);
    // The release of a transaction no failure ended: 0, or -KOS_ETIMEDOUT past `until`, its deadline.
    int32_t (*end)(struct kos_spi_device* d, kos_monotonic_t until);
    int32_t (*bus_close)(struct kos_spi_bus* b);
};

#endif
