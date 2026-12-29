// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The image's one SPI engine. Each function owes what <kickos/driver/spi.h> states of the kos_spi_* call
// of its name on an own bus. The open takes a zeroed handle and fills it only where it returns 0; the
// others are reached with an open bus alone (<kickos/driver/spi_calls.h>).

#ifndef KICKOS_SYSTEM_DRIVER_FRONT_SPI_ENGINE_H
#define KICKOS_SYSTEM_DRIVER_FRONT_SPI_ENGINE_H

#include <kickos/driver/spi.h>

#include <stdint.h>

namespace kickos::spi::engine
{
    int32_t bus_open_window(struct kos_spi_bus* b, uint32_t window, char const* device,
                            struct kos_spi_bus_config const* cfg);
    int32_t device_open(struct kos_spi_device* d, struct kos_spi_bus* b, struct kos_spi_device_config const* cfg);
    int32_t transfer(struct kos_spi_device* d, struct kos_bus_seg const* seg, uint8_t nseg, unsigned char* buf,
                     uint32_t len);
    int32_t bus_close(struct kos_spi_bus* b);
}

#endif
