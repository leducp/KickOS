// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What an open SPI bus runs its calls on: the chip's engine, stored by an open
// (system/driver/front/spi_open.cc), or the messages to a service, stored by a connect
// (user/src/spi_connect.cc). Each function owes what <kickos/driver/spi.h> states of the kos_spi_*
// call of its name, and is reached with an open bus alone. `bus_close` leaves the handle to its
// caller, which clears it on 0.

#ifndef KICKOS_DRIVER_SPI_CALLS_H
#define KICKOS_DRIVER_SPI_CALLS_H

#include <kickos/driver/spi.h>

#include <stdint.h>

struct kos_spi_calls
{
    int32_t (*device_open)(struct kos_spi_device* d, struct kos_spi_bus* b,
                           struct kos_spi_device_config const* cfg);
    int32_t (*transfer)(struct kos_spi_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                        unsigned char* buf, uint32_t len);
    int32_t (*bus_close)(struct kos_spi_bus* b);
};

#endif
