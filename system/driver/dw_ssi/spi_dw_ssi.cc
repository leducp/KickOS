// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Synopsys DW_apb_ssi engine of the SPI class (../front/spi_engine.h): a master paced by its receive
// interrupt. A chip joins by:
//   - a regs/dw_ssi.h in its REGDIR that defines, in kickos::dw_ssi, the block's registers and bits,
//     FIFO_DEPTH and RATE_MAX_HZ, the fastest bit clock the chip carries;
//   - a kos_periph_clock_hz that answers the block's ssi_clk, which nothing changes while a bus is open.
//
// The block's own chip select cannot bracket a transaction: a transfer ends, and the select rises, whenever
// the transmit FIFO runs dry (DW 4.10.9.1.3). A chip select is a GPIO, opened through the caller's grant of
// its port, so the caller is its task's entry thread.
//
// CTRLR0 and BAUDR take a write only while the block is disabled, which is how it rests with no chip select
// asserted. It stays enabled for as long as one is, so that nothing moves its clock output between two
// transfers of a transaction. RXFTLR takes a write in either state (measured on the CV1800B).
//
// CLEANUP, past the deadline of a transfer: nothing after it but stores. A disable stops the block and drops
// what it still holds (DW 4.10.5), so the next transfer waits for nothing either.
//
// "DW" is the RP2040 datasheet, RP-008371-DS-1, for the same block.

#include <kickos/driver/board_lookup.h>
#include <kickos/driver/gpio.h>
#include <kickos/driver/spi.h>
#include <kickos/driver/window.h>

#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/table.h> // KOS_TABLE_NONE

#include <board_devices.h>
#include <gpio_tables.h>
#include <regs/dw_ssi.h>

#include "../front/spi_engine.h"

#include <stdint.h>

namespace
{
    namespace board = KICKOS_CHIP_NAMESPACE::board;
    namespace reg = kickos::dw_ssi;

    // The received frames that wake the thread: the other half of the FIFO clocks on meanwhile.
    constexpr uint32_t RX_LEVEL = reg::FIFO_DEPTH / 2u;

    // Bit clocks of one frame at most: eight bits, and those around them in which the block moves its own
    // chip select (DW 4.10.10.1).
    constexpr uint32_t FRAME_CLOCKS = 12u;
    constexpr uint32_t TAIL_CLOCKS = FRAME_CLOCKS - 8u;

    // The bound's allowance for the timer's granularity and the line's latency.
    constexpr uint32_t SLACK_US = 10000u;

    // The class buffer has one byte per frame, and the block no frame under four bits.
    constexpr uint8_t WORD_BITS_DEFAULT = 8u;
    constexpr uint8_t WORD_BITS_MIN = 4u;
    constexpr uint8_t WORD_BITS_MAX = 8u;

    // DW 4.10.4: even values, bit 0 being dropped.
    constexpr uint32_t BAUDR_MIN = 2u;
    constexpr uint32_t BAUDR_MAX = 65534u;

    // kos_spi_device.prog: CTRLR0 in 15:0 and BAUDR in 31:16.
    constexpr unsigned PROG_CLOCKING = 0u;

    board::device const* row_of(struct kos_spi_bus const* b)
    {
        return static_cast<board::device const*>(b->board);
    }

    // Each chip select an output that starts released.
    int32_t chip_selects_open(board::device const* row)
    {
        struct kos_gpio_mode released = {};
        released.direction = KOS_GPIO_OUTPUT;
        released.level = 1u;
        for (uint32_t i = 0u; row != nullptr and i < row->chip_select_count; i++)
        {
            kos_pin_t const pin = row->chip_selects[i].pin;
            struct kos_gpio cs;
            int32_t const rc = kos_gpio_open_pins(&cs, &pin, 1u, &released);
            if (rc != 0)
            {
                return rc;
            }
        }
        return 0;
    }

    // The handle of a chip select chip_selects_open opened. A chip that translates has its port at an address
    // the grant alone gives.
    struct kos_gpio chip_select(struct kos_spi_bus const* b, uint32_t index)
    {
        uint32_t const pin = row_of(b)->chip_selects[index].pin;
        uint32_t const place = pin % board::GPIO_PORT_PINS;
        struct kos_gpio g = {};
        g.regs = reinterpret_cast<uintptr_t>(
            kos_window_addr(kos_grant_mmio(board::gpio_ports[pin / board::GPIO_PORT_PINS])));
        g.bank = place / board::GPIO_GROUP_PINS;
        g.mask = 1u << (place % board::GPIO_GROUP_PINS);
        return g;
    }

    void chip_select_assert(struct kos_spi_bus const* b, uint32_t index)
    {
        struct kos_gpio const cs = chip_select(b, index);
        kos_gpio_clear(&cs, cs.mask);
    }

    void chip_select_release(struct kos_spi_bus const* b, uint32_t index)
    {
        struct kos_gpio const cs = chip_select(b, index);
        kos_gpio_set(&cs, cs.mask);
    }

    // `clocks` bit clocks at `hz`, rounded up.
    uint32_t clocks_us(uint32_t hz, uint32_t clocks)
    {
        return static_cast<uint32_t>((static_cast<uint64_t>(clocks) * 1000000u + hz - 1u) / hz);
    }

    // Halts a transfer in progress and empties both FIFOs (DW 4.10.5).
    void stop(uintptr_t regs)
    {
        r32(regs + reg::REG_IMR) = 0u;
        r32(regs + reg::REG_SSIENR) = 0u;
    }

    // Waits for the last clock edge, which no interrupt reports: up to two sleeps, none past `until`.
    bool goes_idle(uintptr_t regs, uint32_t hz, kos_monotonic_t until)
    {
        for (uint32_t slept = 0u; slept < 2u; slept++)
        {
            if ((r32(regs + reg::REG_SR) & reg::SR_BUSY) == 0u)
            {
                return true;
            }
            kos_monotonic_t wake = kos_after(kos_monotonic_now(), kos_us(clocks_us(hz, TAIL_CLOCKS)));
            if (wake.ns > until.ns)
            {
                wake = until;
            }
            kos_sleep_until(wake);
        }
        return (r32(regs + reg::REG_SR) & reg::SR_BUSY) == 0u;
    }

    // Why a wait of the engine ended with nothing to show.
    int32_t gave_up(kos_monotonic_t until)
    {
        if (kos_monotonic_now().ns >= until.ns)
        {
            return -KOS_ETIMEDOUT;
        }
        return -KOS_EIO;
    }

    // Clocks `len` frames, up to RX_LEVEL received ones to an interrupt.
    int32_t clock_paced(struct kos_spi_bus const* b, uint32_t hz, unsigned char* buf, uint32_t len,
                        kos_monotonic_t until)
    {
        uintptr_t const regs = b->regs;
        uint32_t const bit = 1u << b->notify_bit;
        kos_duration_t const bound = kos_us(static_cast<int64_t>(clocks_us(hz, reg::FIFO_DEPTH * FRAME_CLOCKS))
                                            + SLACK_US);
        uint32_t level = RX_LEVEL;
        if (len < level)
        {
            level = len;
        }
        r32(regs + reg::REG_RXFTLR) = level - 1u;
        r32(regs + reg::REG_IMR) = reg::INT_RXF;
        kos_monotonic_t stall = {};
        uint32_t sent = 0u;
        uint32_t got = 0u;
        bool moved = true;
        while (true)
        {
            // The receive FIFO has room for every frame in flight, so it cannot overrun.
            while (sent < len and sent - got < reg::FIFO_DEPTH)
            {
                r32(regs + reg::REG_DR) = buf[sent];
                sent++;
            }
            if (moved)
            {
                stall = kos_after(kos_monotonic_now(), bound);
                if (stall.ns > until.ns)
                {
                    stall = until;
                }
            }
            int const waited = kos_notify_wait(bit, stall, nullptr);
            // The interrupt may have raced the expiry.
            if (waited != 0 and kos_notify_wait(bit, KOS_POLL, nullptr) != 0)
            {
                if (waited == -KOS_ETIMEDOUT)
                {
                    return gave_up(until);
                }
                return waited;
            }
            uint32_t take = r32(regs + reg::REG_RXFLR);
            // The last `level` frames stay in the FIFO until all of them are there: fewer raise nothing.
            if (take < len - got and len - got - take < level)
            {
                take = len - got - level;
            }
            for (uint32_t i = 0u; i < take; i++)
            {
                buf[got] = static_cast<unsigned char>(r32(regs + reg::REG_DR));
                got++;
            }
            if (got == len)
            {
                r32(regs + reg::REG_IMR) = 0u;
                return 0;
            }
            moved = take != 0u;
            // A line another block of the chip holds up wakes this thread for ever.
            if (not moved and kos_monotonic_now().ns >= stall.ns)
            {
                return gave_up(until);
            }
        }
    }

    // The divider of the fastest rate at or under `hz`, in whole hertz so that a rate this engine
    // reported is its own answer. Past BAUDR_MAX where the slowest is above it.
    uint32_t derive_divider(uint32_t clk, uint32_t hz)
    {
        if (hz > reg::RATE_MAX_HZ)
        {
            hz = reg::RATE_MAX_HZ;
        }
        uint32_t divider = clk / (hz + 1u) + 1u;
        divider += divider & 1u;
        if (divider < BAUDR_MIN)
        {
            return BAUDR_MIN;
        }
        return divider;
    }

    int32_t bring_up(uintptr_t regs, uint32_t window, board::device const* row)
    {
        stop(regs);
        if (kos_periph_clock_hz(window) == 0u)
        {
            return -KOS_ENOTSUP;
        }
        // A block with no clock or still in reset reads back something else.
        r32(regs + reg::REG_BAUDR) = BAUDR_MAX;
        if (r32(regs + reg::REG_BAUDR) != BAUDR_MAX or r32(regs + reg::REG_IMR) != 0u)
        {
            return -KOS_EIO;
        }
        for (uint32_t i = 0u; row != nullptr and i < row->pin_count; i++)
        {
            int32_t const rc = kos_pinmux_set(row->pins[i].pin, row->pins[i].select);
            if (rc != 0)
            {
                return rc;
            }
        }
        return 0;
    }
}

namespace kickos::spi::engine
{

int32_t bus_open_window(struct kos_spi_bus* b, uint32_t window, char const* device,
                        struct kos_spi_bus_config const* cfg)
{
    if (cfg->irq == KOS_CAP_NONE or cfg->notify == KOS_CAP_NONE)
    {
        return -KOS_EINVAL;
    }
    uintptr_t const regs = kos_device_block_regs(window, reg::SPAN);
    if (regs == 0u)
    {
        return -KOS_EBADF;
    }
    if (kos_notify_bind(cfg->notify) != 0)
    {
        return -KOS_EINVAL;
    }
    board::device const* row = nullptr;
    if (device != nullptr)
    {
        row = kickos::driver::board_device_over(board::devices, board::device_count, device);
        if (row == nullptr)
        {
            return -KOS_ENOENT;
        }
    }
    // Released before the block or the bus's own pins move.
    int32_t rc = chip_selects_open(row);
    if (rc != 0)
    {
        return rc;
    }
    // Through the block's reset, where the chip has one: whatever ran before set registers this engine
    // never writes.
    rc = kos_periph_disable(window);
    if (rc == 0)
    {
        rc = kos_periph_enable(window);
    }
    if (rc != 0)
    {
        return rc;
    }
    rc = bring_up(regs, window, row);
    if (rc != 0)
    {
        stop(regs);
        (void)kos_periph_disable(window);
        return rc;
    }
    b->regs = regs;
    b->window = static_cast<uint16_t>(window);
    b->board = row;
    b->irq = cfg->irq;
    b->notify = cfg->notify;
    b->notify_bit = cfg->notify_bit;
    return 0;
}

int32_t device_open(struct kos_spi_device* d, struct kos_spi_bus* b, struct kos_spi_device_config const* cfg)
{
    if (cfg->rsv != 0u)
    {
        return -KOS_EINVAL;
    }
    if ((cfg->mode & ~static_cast<uint8_t>(KOS_BUS_MODE_CPOL | KOS_BUS_MODE_CPHA
                                          | KOS_BUS_MODE_LSB_FIRST)) != 0u)
    {
        return -KOS_EINVAL;
    }
    if (cfg->hz == 0u)
    {
        return -KOS_EINVAL; // the registers hold the rate of the last transfer's device
    }
    if ((cfg->mode & KOS_BUS_MODE_LSB_FIRST) != 0u)
    {
        return -KOS_ENOTSUP; // every frame starts with its MSB (DW 4.10.10.1)
    }
    uint8_t bits = cfg->word_bits;
    if (bits == 0u)
    {
        bits = WORD_BITS_DEFAULT;
    }
    if (bits < WORD_BITS_MIN or bits > WORD_BITS_MAX)
    {
        return -KOS_ENOTSUP;
    }
    if (cfg->cs != KOS_SPI_CS_NONE and (row_of(b) == nullptr or cfg->cs >= row_of(b)->chip_select_count))
    {
        return -KOS_ENOTSUP; // a chip select the board file does not wire to this bus
    }

    uint32_t const clk = kos_periph_clock_hz(b->window);
    if (clk == 0u)
    {
        return -KOS_ENOTSUP;
    }
    uint32_t const divider = derive_divider(clk, cfg->hz);
    if (divider > BAUDR_MAX)
    {
        return -KOS_ENOTSUP;
    }

    uint32_t ctrlr0 = bits - 1u;
    if ((cfg->mode & KOS_BUS_MODE_CPOL) != 0u)
    {
        ctrlr0 |= reg::CTRLR0_SCPOL;
    }
    if ((cfg->mode & KOS_BUS_MODE_CPHA) != 0u)
    {
        ctrlr0 |= reg::CTRLR0_SCPH;
    }

    *d = {};
    d->bus = b;
    d->hz = clk / divider;
    d->prog[PROG_CLOCKING] = ctrlr0 | (divider << 16);
    d->cs = cfg->cs;
    d->mode = cfg->mode;
    d->word_bits = bits;
    return static_cast<int32_t>(d->hz);
}

int32_t select(struct kos_spi_device* d)
{
    uintptr_t const regs = d->bus->regs;
    // The clock is at this device's idle level before its chip select falls.
    r32(regs + reg::REG_CTRLR0) = d->prog[PROG_CLOCKING] & 0xFFFFu;
    r32(regs + reg::REG_BAUDR) = d->prog[PROG_CLOCKING] >> 16;
    r32(regs + reg::REG_SER) = reg::SER_SLAVE0; // no frame moves without one, wired or not
    r32(regs + reg::REG_SSIENR) = reg::SSIENR_SSI_EN;
    if (d->cs != KOS_SPI_CS_NONE)
    {
        chip_select_assert(d->bus, d->cs);
    }
    return 0;
}

int32_t clock(struct kos_spi_device* d, unsigned char* buf, uint32_t len, kos_monotonic_t until, bool)
{
    uintptr_t const regs = d->bus->regs;
    int32_t rc = clock_paced(d->bus, d->hz, buf, len, until);
    // The last frame is received half a bit clock or more before its last edge (DW 4.10.10.1).
    if (rc == 0 and not goes_idle(regs, d->hz, until))
    {
        rc = gave_up(until);
    }
    if (rc != 0)
    {
        stop(regs);
    }
    return rc;
}

void release(struct kos_spi_device* d)
{
    if (d->cs != KOS_SPI_CS_NONE)
    {
        chip_select_release(d->bus, d->cs);
    }
    stop(d->bus->regs);
}

int32_t bus_close(struct kos_spi_bus* b)
{
    stop(b->regs);
    for (uint32_t i = 0u; row_of(b) != nullptr and i < row_of(b)->chip_select_count; i++)
    {
        chip_select_release(b, i);
    }
    return kos_periph_disable(b->window);
}

}
