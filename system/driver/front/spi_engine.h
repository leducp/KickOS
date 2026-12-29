// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The image's one SPI engine, which owes what <kickos/driver/spi.h> states of an own bus. The open takes a
// zeroed handle and fills it only where it returns 0; the others are reached with an open bus alone
// (<kickos/driver/spi_calls.h>).

#ifndef KICKOS_SYSTEM_DRIVER_FRONT_SPI_ENGINE_H
#define KICKOS_SYSTEM_DRIVER_FRONT_SPI_ENGINE_H

#include <kickos/driver/spi.h>

#include <stdint.h>

namespace kickos::spi::engine
{
    int32_t bus_open_window(struct kos_spi_bus* b, uint32_t window, char const* device,
                            struct kos_spi_bus_config const* cfg);
    int32_t device_open(struct kos_spi_device* d, struct kos_spi_bus* b, struct kos_spi_device_config const* cfg);
    // Applies the setting of `d` and asserts its chip select, or leaves it to the first word.
    int32_t select(struct kos_spi_device* d);
    // Clocks `len` bytes under the chip select, however many calls apart: 0, or the refusal with the controller
    // stopped, -KOS_ETIMEDOUT for `until`. `last` says that the chip select is released next.
    int32_t clock(struct kos_spi_device* d, unsigned char* buf, uint32_t len, kos_monotonic_t until, bool last);
    // Releases the chip select, after a failed clock too.
    void release(struct kos_spi_device* d);
    int32_t bus_close(struct kos_spi_bus* b);
}

#endif
