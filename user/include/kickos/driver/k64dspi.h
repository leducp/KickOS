// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The K64F DSPI SPI bus SERVICE. A client reaches it through the SPI class
// <kickos/driver/spi.h> with kickos_spi_proxy linked as its backend. Device slots are tracked
// by the caller's own request byte, so several devices behind ONE client are supported and
// several mutually-untrusting clients are not.
//
// Chip select is a SOFTWARE GPIO, one of the chip selects the board file wires to the bus, NOT
// hardware PCS0: DSPI's CONT/PCS model has no zero-clock CS deassert, so releasing hardware PCS0
// clocked a trailing dummy byte that corrupted length-sensitive LAN9252 mailbox writes.

#ifndef KICKOS_DRIVER_K64DSPI_H
#define KICKOS_DRIVER_K64DSPI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    struct kos_driver_start;

    // The SPI bus driver's START: the bus pins muxed, then the bring-up. Returns 0, or a
    // negative -KOS_E*.
    int k64dspi_spi_start(struct kos_driver_start const* start);

    // Mux the pins the board file wires to the DSPI `device` names, a /raw path: its signals at
    // the selector the chip file names, its chip selects as GPIO. The caller's task holds
    // `device`, and so those pins. Returns 0, -KOS_EINVAL for a null `device`, -KOS_ENOENT for
    // one no board device is over, or kos_pinmux_set's refusal.
    int32_t k64dspi_bus_mux(char const* device);

#ifdef __cplusplus
}
#endif

#endif
