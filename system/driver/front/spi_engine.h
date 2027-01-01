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
    // `b->board` is the board row over `device`, null without one.
    int32_t bus_open_window(struct kos_spi_bus* b, uint32_t window, char const* device,
                            struct kos_spi_bus_config const* cfg);
    int32_t device_open(struct kos_spi_device* d, struct kos_spi_bus* b, struct kos_spi_device_config const* cfg);
    // Applies the setting of `d` and asserts its chip select, or leaves it to the first word. First it releases any
    // chip select, and drops or clocks out any byte, that a thread which ended on the bus left.
    int32_t select(struct kos_spi_device* d);
    // Clocks `len` bytes under the chip select, however many calls apart: 0, or a refusal, -KOS_ETIMEDOUT for
    // `until` and -KOS_EIO for a controller that stopped before it. `last` says that the chip select is released
    // next. After a refusal it always is. After a wait that answered -KOS_ECANCELED neither this nor the release
    // makes a system call: the thread would end there.
    int32_t clock(struct kos_spi_device* d, unsigned char const* tx, unsigned char* rx, uint32_t len,
                  kos_monotonic_t until, bool last);
    // Releases the chip select. The last clock edge is out by then, or after a refused clock the controller is
    // stopped.
    void release(struct kos_spi_device* d);
    int32_t bus_close(struct kos_spi_bus* b);

    // The byte a transfer sends at `i`: `tx` is null where it sends zeros.
    inline uint32_t byte_out(unsigned char const* tx, uint32_t i)
    {
        if (tx == nullptr)
        {
            return 0u;
        }
        return tx[i];
    }

    // Keeps the frame that came in at `i`: `rx` is null where they are dropped.
    inline void byte_in(unsigned char* rx, uint32_t i, uint32_t frame)
    {
        if (rx != nullptr)
        {
            rx[i] = static_cast<unsigned char>(frame);
        }
    }
}

#endif
