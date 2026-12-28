// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The calls of <kickos/driver/spi.h> on a bus another task serves, as messages of <kickos/sys/bus.h> to
// its endpoint, the `ep` of the bus. The open and the close of such a bus send nothing: its controller
// belongs to the task that holds the window.

#ifndef KICKOS_SYSTEM_DRIVER_FRONT_SPI_PROXY_H
#define KICKOS_SYSTEM_DRIVER_FRONT_SPI_PROXY_H

#include <kickos/driver/spi.h>

#include <stdint.h>

namespace kickos::spi::proxy
{
    // Out of line: a transfer holds a whole message on its stack, and a packaged driver's thread calls
    // the front that names it.
    [[gnu::noinline]] int32_t device_open(struct kos_spi_device* d, struct kos_spi_bus* b,
                                          struct kos_spi_device_config const* cfg);
    [[gnu::noinline]] int32_t transfer(struct kos_spi_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                                       unsigned char* buf, uint32_t len);
}

#endif
