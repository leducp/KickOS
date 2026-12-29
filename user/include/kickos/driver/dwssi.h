// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI bus service of the Synopsys DW_apb_ssi, on the CV1800B. A client reaches it through the SPI
// class <kickos/driver/spi.h>.
//
// The engine takes the fastest rate its divider reaches at or under the one asked: the block's clock
// over an even number from 2 to 65534, and no more than the chip carries. It clocks frames of 4 to 8 bits
// in the four clock modes. The hardware sends the most significant bit first and nothing else.
//
// The chip select is a GPIO, one of those the board file wires to the bus, or none: the block's own rises
// whenever its transmit FIFO runs dry.

#ifndef KICKOS_DRIVER_DWSSI_H
#define KICKOS_DRIVER_DWSSI_H

#ifdef __cplusplus
extern "C"
{
#endif

    struct kos_driver_start;

    // The SPI bus driver's START. Returns 0, or a negative -KOS_E*.
    int dwssi_start(struct kos_driver_start const* start);

#ifdef __cplusplus
}
#endif

#endif
