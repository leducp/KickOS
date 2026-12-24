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
//
// The engine takes the fastest rate the divider reaches at or under the one asked, half the bus
// clock at most. Both halves of the clock last the same at every rate but those only the double
// baud rate bit reaches with an odd prescaler (K64 Sub-Family RM Rev. 4, Table 50-2, SPI SCK Duty
// Cycle). Off the 60 MHz bus clock:
//
//   rate        the two halves      the short one
//   30 MHz      50 and 50 percent   17 ns
//   20 MHz      33 and 67           17 ns
//   12 MHz      40 and 60           33 ns
//   8.57 MHz    43 and 57           50 ns
//
// 6.67, 4 and 2.86 MHz are split as 20, 12 and 8.57 MHz are. The table swaps the halves between
// CPHA 0 and CPHA 1, names no CPOL and does not say which half is which, so in all four modes take
// either as the short one. A device whose data sheet asks for a longer half is opened at a lower
// rate: at 20 MHz it must accept the short half of a 30 MHz clock.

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
