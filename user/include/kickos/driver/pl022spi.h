// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI bus service of the Arm PL022, on the RP2040, the RP2350 and the QEMU MPS2 machines. A client
// reaches it through the SPI class <kickos/driver/spi.h>, with kickos_spi_proxy as its backend.
//
// The engine takes the fastest rate its divider reaches at or under the one asked: the block's clock
// over an even number from 2 to 254, times 1 to 256. It clocks frames of 4 to 8 bits in the four clock
// modes. The hardware sends the most significant bit first and nothing else.
//
// The chip select is a GPIO, one of those the board file wires to the bus, or none: the block's own rises
// between two frames of a transaction.

#ifndef KICKOS_DRIVER_PL022SPI_H
#define KICKOS_DRIVER_PL022SPI_H

#ifdef __cplusplus
extern "C"
{
#endif

    struct kos_driver_start;

    // The SPI bus driver's START. Returns 0, or a negative -KOS_E*.
    int pl022spi_start(struct kos_driver_start const* start);

#ifdef __cplusplus
}
#endif

#endif
