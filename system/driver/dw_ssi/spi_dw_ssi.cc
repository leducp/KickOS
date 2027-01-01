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
// the transmit FIFO runs dry (DW 4.10.9.1.3). A chip select is a GPIO, opened through the task's grant of
// its port. The port's address is in the device handle: the grant answers it in a system call, which a cancelled
// thread does not survive, and it still has to release the chip select.
//
// CTRLR0 and BAUDR take a write only while the block is disabled, which is how it rests with no chip select
// asserted. It stays enabled for as long as one is, so that nothing moves its clock output between two
// transfers of a transaction. RXFTLR takes a write in either state (measured on the CV1800B).
//
// THE BOUND of a controller that stopped: a wait of 96 bit clocks and SLACK_US in which no byte came, and two
// sleeps of TAIL_CLOCKS for the last clock edge. A disable stops the block and drops what it still holds
// (DW 4.10.5), so the transfer after one that failed waits for nothing.
//
// "DW" is the RP2040 datasheet, RP-008371-DS-1, for the same block.

#include <kickos/driver/board_lookup.h>
#include <kickos/driver/gpio.h>
#include <kickos/driver/spi.h>
#include <kickos/driver/window.h>

#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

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

    // kos_spi_device.prog: CTRLR0 in 15:0 and BAUDR in 31:16, then the address of the chip select's port,
    // shifted. The user addresses of a chip that translates (Sv39) are under 2^38.
    constexpr unsigned PROG_CLOCKING = 0u;
    constexpr unsigned PROG_PORT = 1u;
    constexpr unsigned PORT_SHIFT = 8u;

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

    // Where the task reaches the port of `pin`, which a chip that translates has at an address the grant alone gives.
    uintptr_t port_of(uint32_t pin)
    {
        struct kos_window port;
        (void)kos_find_device(board::gpio_ports[pin / board::GPIO_PORT_PINS], &port); // the open found it
        return reinterpret_cast<uintptr_t>(port.address);
    }

    // The handle of a chip select chip_selects_open opened.
    struct kos_gpio chip_select(uint32_t pin, uintptr_t port)
    {
        uint32_t const place = pin % board::GPIO_PORT_PINS;
        struct kos_gpio g = {};
        g.regs = port;
        g.bank = place / board::GPIO_GROUP_PINS;
        g.mask = 1u << (place % board::GPIO_GROUP_PINS);
        return g;
    }

    struct kos_gpio chip_select_of(struct kos_spi_device const* d)
    {
        return chip_select(row_of(d->bus)->chip_selects[d->cs].pin,
                           static_cast<uintptr_t>(d->prog[PROG_PORT]) << PORT_SHIFT);
    }

    void chip_selects_release(struct kos_spi_bus const* b)
    {
        for (uint32_t i = 0u; row_of(b) != nullptr and i < row_of(b)->chip_select_count; i++)
        {
            uint32_t const pin = row_of(b)->chip_selects[i].pin;
            struct kos_gpio const cs = chip_select(pin, port_of(pin));
            kos_gpio_set(&cs, cs.mask);
        }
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

    // Waits for the last clock edge, which no interrupt reports: up to two sleeps.
    bool goes_idle(uintptr_t regs, uint32_t hz)
    {
        for (uint32_t slept = 0u; slept < 2u; slept++)
        {
            if ((r32(regs + reg::REG_SR) & reg::SR_BUSY) == 0u)
            {
                return true;
            }
            kos_sleep_for(kos_us(clocks_us(hz, TAIL_CLOCKS)));
        }
        return (r32(regs + reg::REG_SR) & reg::SR_BUSY) == 0u;
    }

    // Clocks `len` frames, up to RX_LEVEL received ones to an interrupt.
    int32_t clock_paced(struct kos_spi_bus const* b, uint32_t hz, unsigned char const* tx, unsigned char* rx,
                        uint32_t len, kos_monotonic_t until)
    {
        uintptr_t const regs = b->regs;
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
            kos_monotonic_t const now = kos_monotonic_now();
            if (until.ns <= now.ns)
            {
                return -KOS_ETIMEDOUT;
            }
            // The receive FIFO has room for every frame in flight, so it cannot overrun.
            while (sent < len and sent - got < reg::FIFO_DEPTH)
            {
                r32(regs + reg::REG_DR) = kickos::spi::engine::byte_out(tx, sent);
                sent++;
            }
            if (moved)
            {
                stall = kos_after(now, bound);
            }
            kos_monotonic_t wake = until;
            if (stall.ns < until.ns)
            {
                wake = stall;
            }
            int waited = kos_event_wait(b->event, wake, nullptr);
            if (waited == -KOS_ETIMEDOUT)
            {
                // The interrupt may have raced the expiry.
                waited = kos_event_wait(b->event, KOS_POLL, nullptr);
                if (waited == -KOS_EAGAIN)
                {
                    waited = -KOS_ETIMEDOUT;
                    if (stall.ns < until.ns)
                    {
                        waited = -KOS_EIO;
                    }
                }
            }
            if (waited != 0)
            {
                return waited; // with no second look: a cancelled thread ends at its next system call
            }
            uint32_t take = r32(regs + reg::REG_RXFLR);
            // The last `level` frames stay in the FIFO until all of them are there: fewer raise nothing.
            if (take < len - got and len - got - take < level)
            {
                take = len - got - level;
            }
            for (uint32_t i = 0u; i < take; i++)
            {
                kickos::spi::engine::byte_in(rx, got, r32(regs + reg::REG_DR));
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
                return -KOS_EIO;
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
    if (cfg->event.bits == 0u)
    {
        return -KOS_EACCES;
    }
    uintptr_t const regs = kos_device_block_regs(window, reg::SPAN);
    if (regs == 0u)
    {
        return -KOS_EBADF;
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
    b->event = cfg->event;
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

    uintptr_t port = 0u;
    if (cfg->cs != KOS_SPI_CS_NONE)
    {
        port = port_of(row_of(b)->chip_selects[cfg->cs].pin);
    }
    uint32_t const port_word = static_cast<uint32_t>(port >> PORT_SHIFT);
    if ((static_cast<uintptr_t>(port_word) << PORT_SHIFT) != port)
    {
        return -KOS_ENOTSUP;
    }

    *d = {};
    d->bus = b;
    d->hz = clk / divider;
    d->prog[PROG_CLOCKING] = ctrlr0 | (divider << 16);
    d->prog[PROG_PORT] = port_word;
    d->cs = cfg->cs;
    d->mode = cfg->mode;
    d->word_bits = bits;
    return static_cast<int32_t>(d->hz);
}

int32_t select(struct kos_spi_device* d)
{
    uintptr_t const regs = d->bus->regs;
    // SER is clear at rest. Set, a thread that ended in a transfer left the block enabled, or a chip select asserted.
    if (r32(regs + reg::REG_SER) != 0u)
    {
        chip_selects_release(d->bus);
        stop(regs);
    }
    // The clock is at this device's idle level before its chip select falls.
    r32(regs + reg::REG_CTRLR0) = d->prog[PROG_CLOCKING] & 0xFFFFu;
    r32(regs + reg::REG_BAUDR) = d->prog[PROG_CLOCKING] >> 16;
    r32(regs + reg::REG_SER) = reg::SER_SLAVE0; // no frame moves without one, wired or not
    r32(regs + reg::REG_SSIENR) = reg::SSIENR_SSI_EN;
    if (d->cs != KOS_SPI_CS_NONE)
    {
        struct kos_gpio const cs = chip_select_of(d);
        kos_gpio_clear(&cs, cs.mask);
    }
    return 0;
}

int32_t clock(struct kos_spi_device* d, unsigned char const* tx, unsigned char* rx, uint32_t len,
              kos_monotonic_t until, bool)
{
    uintptr_t const regs = d->bus->regs;
    int32_t rc = clock_paced(d->bus, d->hz, tx, rx, len, until);
    // The last frame is received half a bit clock or more before its last edge (DW 4.10.10.1).
    if (rc == 0 and not goes_idle(regs, d->hz))
    {
        rc = -KOS_EIO;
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
        struct kos_gpio const cs = chip_select_of(d);
        kos_gpio_set(&cs, cs.mask);
    }
    stop(d->bus->regs);
    r32(d->bus->regs + reg::REG_SER) = 0u; // last: still set, it is the mark of what a thread that ended left
}

int32_t bus_close(struct kos_spi_bus* b)
{
    stop(b->regs);
    chip_selects_release(b);
    return kos_periph_disable(b->window);
}

}
