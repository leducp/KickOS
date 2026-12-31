// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Synopsys DW_apb_i2c engine of the I2C class <kickos/driver/i2c.h>. A chip joins by:
//   - a regs/dw_i2c.h in its REGDIR that defines, in kickos::dw_i2c, the block's registers and bits,
//     FIFO_DEPTH and RATE_MAX_HZ;
//   - a kos_periph_clock_hz that answers the block's ic_clk, which nothing changes while a bus is open;
//   - a clock a thread reads with no system call (KICKOS_CLOCK_USER), as a cancelled transfer times its
//     cleanup;
//   - a kos_periph_disable that puts the block in reset, which kos_periph_enable releases: the one way
//     to get a controller off a bus that a device holds.
//
// The block's behaviour is from the RP2040 datasheet, RP-008371-DS-1, sec.4.3: "DW" in this folder.

#ifndef KICKOS_SYSTEM_DRIVER_DW_I2C_DW_I2C_H
#define KICKOS_SYSTEM_DRIVER_DW_I2C_DW_I2C_H

#include <kickos/driver/i2c.h>

#include "../front/i2c_timing.h"

#include <stdint.h>

namespace kickos::i2c::dw
{
    inline constexpr uint32_t ENGINE = KOS_I2C_ENGINE_ADDR_10BIT;

    // The most commands the engine keeps in the transmit FIFO, which an expired transfer still lets
    // out ahead of its STOP.
    inline constexpr uint32_t QUEUE = 16u;

    // In SCL periods. An address is three bytes at most, a 10-bit read's, with a restart inside.
    inline constexpr uint32_t BYTE_PERIODS = 9u;
    inline constexpr uint32_t START_PERIODS = 4u;
    inline constexpr uint32_t STOP_PERIODS = 4u;
    inline constexpr uint32_t IDLE_PERIODS = 2u;
    // A command that left the FIFO is on the wire, or fetched behind the one that is.
    inline constexpr uint32_t UNPROVEN = 2u;

    constexpr uint32_t address_periods(bool ten_bit)
    {
        if (ten_bit)
        {
            return 3u * BYTE_PERIODS + 2u;
        }
        return BYTE_PERIODS + 1u;
    }

    // What one kos_i2c_transfer runs past `until` at most, each period as timing::period_max_ns has
    // it: the queue and the command that adds the STOP, each opening a segment, then the STOP, the
    // controller going idle and its disable.
    inline constexpr uint32_t CLEANUP_PERIODS = (QUEUE + UNPROVEN + 1u) * BYTE_PERIODS
                                                + KOS_I2C_SEG_MAX * address_periods(true) + STOP_PERIODS
                                                + 2u * IDLE_PERIODS;

    constexpr int64_t cleanup_ns(uint32_t hz)
    {
        return static_cast<int64_t>(CLEANUP_PERIODS) * timing::period_max_ns(hz);
    }

    int32_t bus_open_window(struct kos_i2c_bus* b, uint32_t window, char const* device,
                            struct kos_i2c_bus_config const* cfg);
    int32_t device_open(struct kos_i2c_device* d, struct kos_i2c_bus* b,
                        struct kos_i2c_device_config const* cfg);
    int32_t transfer(struct kos_i2c_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                     unsigned char* buf, uint32_t len, kos_monotonic_t until, uint32_t* xferred);
    int32_t bus_close(struct kos_i2c_bus* b);
}

#endif
