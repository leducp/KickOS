// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Arm PL022 engine of the SPI class (../front/spi_engine.h): a master paced by its receive
// interrupt, for a thread that already holds the block's window, its interrupt line and, where the
// board wires a chip select, the window of the GPIO port.
//
// The block's own chip select cannot bracket a transaction: it pulses high between two frames when
// SPH is 0, and rises whenever the transmit FIFO runs dry (4.4.3.10, 4.4.3.11). A chip select is a GPIO.
//
// THE BOUND of a controller that stopped: a wait of 96 bit clocks and SLACK_US in which no byte came, or, for a
// transfer of one to three bytes and for the last clock edge, two sleeps of the frames' own length. After a
// transfer that failed, the next one first clocks out what the block still holds, eight frames at most at the
// rate they were queued at, two sleeps of 96 bit clocks.
//
// Sections and tables are those of the RP2040 datasheet, RP-008371-DS-1.

#include <kickos/driver/board_lookup.h>
#include <kickos/driver/spi.h>
#include <kickos/driver/window.h>

#include <kickos/chip_limits.h> // KICKOS_CHIP_GPIO
#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/table.h> // KOS_TABLE_NONE

#if KICKOS_CHIP_GPIO
#include <kickos/chip_mmap.h>
#include <kickos/driver/gpio.h>
#endif

#include <board_devices.h>

#include "../front/spi_engine.h"
#include "pl022_regs.h"

#include <stdint.h>

namespace
{
    namespace board = KICKOS_CHIP_NAMESPACE::board;
    namespace pl022 = kickos::pl022;

    // Bit clocks of one frame at most: eight bits, and the clocks around them in which the block
    // moves its own chip select (4.4.3.10).
    constexpr uint32_t FRAME_CLOCKS = 12u;
    constexpr uint32_t TAIL_CLOCKS = FRAME_CLOCKS - 8u;

    // The bound's allowance for the timer's granularity and the line's latency.
    constexpr uint32_t SLACK_US = 10000u;

    // The class buffer has one byte per frame, and the part no frame under four bits (Table 497).
    constexpr uint8_t WORD_BITS_DEFAULT = 8u;
    constexpr uint8_t WORD_BITS_MIN = 4u;
    constexpr uint8_t WORD_BITS_MAX = 8u;

    // kos_spi_device.prog slots.
    constexpr unsigned PROG_CR0 = 0u;
    constexpr unsigned PROG_CPSR = 1u;

    board::device const* row_of(struct kos_spi_bus const* b)
    {
        return static_cast<board::device const*>(b->board);
    }

#if KICKOS_CHIP_GPIO
    // The chips with a PL022 and a GPIO class are the RP2040 and the RP2350, whose pins are all SIO's.
    constexpr uintptr_t GPIO_PORT = KICKOS_CHIP_NAMESPACE::mmap::SIO_BASE;
    constexpr uint32_t PORT_REG_PINS = 32u;

    struct kos_gpio chip_select(struct kos_spi_bus const* b, uint32_t index)
    {
        uint32_t const pin = row_of(b)->chip_selects[index].pin;
        struct kos_gpio g = {};
        g.regs = GPIO_PORT;
        g.mask = 1u << (pin % PORT_REG_PINS);
        g.bank = pin / PORT_REG_PINS;
        return g;
    }

    // Each chip select an output that starts released.
    int32_t chip_selects_open(board::device const* row)
    {
        if (row->chip_select_count == 0u)
        {
            return 0;
        }
        uint32_t const port = kos_device_window_at(GPIO_PORT);
        if (port == KOS_TABLE_NONE)
        {
            return -KOS_EACCES;
        }
        struct kos_gpio_mode released = {};
        released.direction = KOS_GPIO_OUTPUT;
        released.level = 1u;
        for (uint32_t i = 0u; i < row->chip_select_count; i++)
        {
            kos_pin_t const pin = row->chip_selects[i].pin;
            struct kos_gpio cs;
            int32_t const rc = kos_gpio_open_window(&cs, port, &pin, 1u, &released);
            if (rc != 0)
            {
                return rc;
            }
        }
        return 0;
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
#else
    // No board of this chip wires a chip select, and kos_spi_device_open refuses one.
    int32_t chip_selects_open(board::device const*)
    {
        return 0;
    }

    void chip_select_assert(struct kos_spi_bus const*, uint32_t)
    {
    }

    void chip_select_release(struct kos_spi_bus const*, uint32_t)
    {
    }
#endif

    void chip_selects_release(struct kos_spi_bus const* b)
    {
        for (uint32_t i = 0u; row_of(b) != nullptr and i < row_of(b)->chip_select_count; i++)
        {
            chip_select_release(b, i);
        }
    }

    int32_t pins_route(board::device const* row)
    {
        for (uint32_t i = 0u; i < row->pin_count; i++)
        {
            int32_t const rc = kos_pinmux_set(row->pins[i].pin, row->pins[i].select);
            if (rc != 0)
            {
                return rc;
            }
        }
        return 0;
    }

    // `clocks` bit clocks at `hz`, rounded up.
    uint32_t clocks_us(uint32_t hz, uint32_t clocks)
    {
        return static_cast<uint32_t>((static_cast<uint64_t>(clocks) * 1000000u + hz - 1u) / hz);
    }

    // Waits for the last clock edge, which no interrupt reports: up to two sleeps of `clocks`, `until` at most.
    bool goes_idle(uintptr_t regs, uint32_t hz, uint32_t clocks, kos_monotonic_t until)
    {
        for (uint32_t slept = 0u; slept < 2u; slept++)
        {
            if ((r32(regs + pl022::SR) & pl022::SR_BSY) == 0u)
            {
                return true;
            }
            kos_monotonic_t wake = kos_after(kos_monotonic_now(), kos_us(clocks_us(hz, clocks)));
            if (until.ns < wake.ns)
            {
                wake = until;
            }
            kos_sleep_until(wake);
        }
        return (r32(regs + pl022::SR) & pl022::SR_BSY) == 0u;
    }

    // The bit clock (4.4.3.6.1), rounded down.
    uint32_t rate_of(uint32_t clk, uint32_t cpsr, uint32_t scr)
    {
        return clk / (cpsr * (1u + scr));
    }

    // The bit clock the registers hold, or 0 for none.
    uint32_t rate_in_place(struct kos_spi_bus const* b)
    {
        uint32_t const cpsr = r32(b->regs + pl022::CPSR);
        if (cpsr == 0u)
        {
            return 0u;
        }
        uint32_t const scr = (r32(b->regs + pl022::CR0) >> pl022::CR0_SCR_S) & pl022::CR0_SCR_MAX;
        return rate_of(kos_periph_clock_hz(b->window), cpsr, scr);
    }

    void stop(uintptr_t regs)
    {
        r32(regs + pl022::IMSC) = 0u;
        r32(regs + pl022::CR1) = 0u;
    }

    // Leaves the block disabled with both FIFOs empty, or answers false. The part cannot drop a frame
    // it has queued: those a stalled transfer or a dead driver left are clocked out, so call it with
    // every chip select released.
    bool settle(struct kos_spi_bus const* b)
    {
        uintptr_t const regs = b->regs;
        r32(regs + pl022::IMSC) = 0u;
        if ((r32(regs + pl022::SR) & pl022::SR_BSY) != 0u)
        {
            uint32_t const hz = rate_in_place(b);
            r32(regs + pl022::CR1) = pl022::CR1_SSE;
            if (hz == 0u or not goes_idle(regs, hz, pl022::FIFO_DEPTH * FRAME_CLOCKS, KOS_NEVER))
            {
                stop(regs);
                return false;
            }
        }
        r32(regs + pl022::CR1) = 0u;
        for (uint32_t i = 0u; i < pl022::FIFO_DEPTH and (r32(regs + pl022::SR) & pl022::SR_RNE) != 0u; i++)
        {
            (void)static_cast<uint32_t>(r32(regs + pl022::DR));
        }
        r32(regs + pl022::ICR) = pl022::INT_RT | pl022::INT_ROR;
        return true;
    }

    // Clocks fewer frames than INT_RX waits for. INT_RT would cover them, but it comes a timeout after
    // the last one, and QEMU's PL022 never raises it.
    int32_t clock_few(uintptr_t regs, uint32_t hz, unsigned char const* tx, unsigned char* rx, uint32_t len,
                      kos_monotonic_t until)
    {
        if (until.ns <= kos_monotonic_now().ns)
        {
            return -KOS_ETIMEDOUT;
        }
        for (uint32_t i = 0u; i < len; i++)
        {
            r32(regs + pl022::DR) = kickos::spi::engine::byte_out(tx, i);
        }
        if (not goes_idle(regs, hz, len * FRAME_CLOCKS, until))
        {
            if (until.ns <= kos_monotonic_now().ns)
            {
                return -KOS_ETIMEDOUT;
            }
            return -KOS_EIO;
        }
        for (uint32_t i = 0u; i < len; i++)
        {
            if ((r32(regs + pl022::SR) & pl022::SR_RNE) == 0u)
            {
                return -KOS_EIO;
            }
            kickos::spi::engine::byte_in(rx, i, r32(regs + pl022::DR));
        }
        return 0;
    }

    // Clocks RX_LEVEL frames or more on INT_RX.
    int32_t clock_paced(struct kos_spi_bus const* b, uint32_t hz, unsigned char const* tx, unsigned char* rx,
                        uint32_t len, kos_monotonic_t until)
    {
        uintptr_t const regs = b->regs;
        kos_duration_t const bound = kos_us(static_cast<int64_t>(clocks_us(hz, pl022::FIFO_DEPTH * FRAME_CLOCKS))
                                            + SLACK_US);
        kos_monotonic_t stall = {};
        uint32_t sent = 0u;
        uint32_t got = 0u;
        bool moved = true;
        r32(regs + pl022::IMSC) = pl022::INT_RX;
        while (true)
        {
            kos_monotonic_t const now = kos_monotonic_now();
            if (until.ns <= now.ns)
            {
                return -KOS_ETIMEDOUT;
            }
            // The receive FIFO has room for every frame in flight, so it cannot overrun.
            while (sent < len and sent - got < pl022::FIFO_DEPTH)
            {
                r32(regs + pl022::DR) = kickos::spi::engine::byte_out(tx, sent);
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
            uint32_t const before = got;
            while (len - got > pl022::RX_LEVEL and (r32(regs + pl022::SR) & pl022::SR_RNE) != 0u)
            {
                kickos::spi::engine::byte_in(rx, got, r32(regs + pl022::DR));
                got++;
            }
            // The last RX_LEVEL frames stay in the FIFO until all of them are there: fewer raise nothing.
            if (len - got == pl022::RX_LEVEL and (r32(regs + pl022::RIS) & pl022::INT_RX) != 0u)
            {
                while (got < len)
                {
                    kickos::spi::engine::byte_in(rx, got, r32(regs + pl022::DR));
                    got++;
                }
                r32(regs + pl022::IMSC) = 0u;
                return 0;
            }
            moved = got != before;
            // A line another block of the chip holds up wakes this thread for ever.
            if (not moved and kos_monotonic_now().ns >= stall.ns)
            {
                return -KOS_EIO;
            }
        }
    }

    // The divider of the fastest rate at or under `hz`, in whole hertz so that a rate this engine
    // reported is its own answer: CPSDVSR even, times 1 + SCR. False where the slowest is above it.
    // A served bus runs this for every transfer: no divider is under `want` made even, so the first pass ends
    // it for every rate from 1/512 of the clock up.
    bool derive_divider(uint32_t clk, uint32_t hz, uint32_t* cpsr, uint32_t* scr)
    {
        uint32_t const want = static_cast<uint32_t>(clk / (static_cast<uint64_t>(hz) + 1u)) + 1u;
        uint32_t best = UINT32_MAX;
        for (uint32_t c = pl022::CPSR_MIN; c <= pl022::CPSR_MAX; c += 2u)
        {
            uint32_t const s = (want - 1u) / c;
            uint32_t const divider = c * (s + 1u);
            if (s <= pl022::CR0_SCR_MAX and divider < best)
            {
                best = divider;
                *cpsr = c;
                *scr = s;
            }
            if (best <= want + (want & 1u))
            {
                break;
            }
        }
        return best != UINT32_MAX;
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
    uintptr_t const regs = kos_device_block_regs(window, pl022::EXTENT);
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
        // Released before the bus's own pins move.
        int32_t const rc = chip_selects_open(row);
        if (rc != 0)
        {
            return rc;
        }
    }
    int32_t const enabled = kos_periph_enable(window);
    if (enabled != 0)
    {
        return enabled;
    }
    struct kos_spi_bus found = {};
    found.regs = regs;
    found.window = static_cast<uint16_t>(window);
    found.board = row;
    found.event = cfg->event;
    if (not settle(&found))
    {
        return -KOS_EIO;
    }
    r32(regs + pl022::DMACR) = 0u;
    if (row != nullptr)
    {
        int32_t const rc = pins_route(row);
        if (rc != 0)
        {
            return rc;
        }
    }
    *b = found;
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
        return -KOS_ENOTSUP; // 4.4.3.7: every frame starts with its MSB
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
    uint32_t cpsr = 0u;
    uint32_t scr = 0u;
    if (not derive_divider(clk, cfg->hz, &cpsr, &scr))
    {
        return -KOS_ENOTSUP;
    }

    uint32_t cr0 = (scr << pl022::CR0_SCR_S) | (static_cast<uint32_t>(bits - 1u) & pl022::CR0_DSS_MASK);
    if ((cfg->mode & KOS_BUS_MODE_CPOL) != 0u)
    {
        cr0 |= pl022::CR0_SPO;
    }
    if ((cfg->mode & KOS_BUS_MODE_CPHA) != 0u)
    {
        cr0 |= pl022::CR0_SPH;
    }

    *d = {};
    d->bus = b;
    d->hz = rate_of(clk, cpsr, scr);
    d->prog[PROG_CR0] = cr0;
    d->prog[PROG_CPSR] = cpsr;
    d->cs = cfg->cs;
    d->mode = cfg->mode;
    d->word_bits = bits;
    return static_cast<int32_t>(d->hz);
}

int32_t select(struct kos_spi_device* d)
{
    struct kos_spi_bus const* const b = d->bus;
    uintptr_t const regs = b->regs;
    chip_selects_release(b); // a thread that ended in a transfer left its own asserted
    if (not settle(b))
    {
        return -KOS_EIO;
    }
    // The clock is at this device's idle level before its chip select falls.
    r32(regs + pl022::CR0) = d->prog[PROG_CR0];
    r32(regs + pl022::CPSR) = d->prog[PROG_CPSR];
    r32(regs + pl022::CR1) = pl022::CR1_SSE;
    if (d->cs != KOS_SPI_CS_NONE)
    {
        chip_select_assert(b, d->cs);
    }
    return 0;
}

int32_t clock(struct kos_spi_device* d, unsigned char const* tx, unsigned char* rx, uint32_t len,
              kos_monotonic_t until, bool)
{
    struct kos_spi_bus const* const b = d->bus;
    int32_t rc = 0;
    if (len < pl022::RX_LEVEL)
    {
        rc = clock_few(b->regs, d->hz, tx, rx, len, until);
    }
    else
    {
        rc = clock_paced(b, d->hz, tx, rx, len, until);
    }
    // The last frame is received half a bit clock or more before its last edge (4.4.3.10).
    if (rc == 0 and not goes_idle(b->regs, d->hz, TAIL_CLOCKS, KOS_NEVER))
    {
        rc = -KOS_EIO;
    }
    if (rc != 0)
    {
        stop(b->regs);
    }
    return rc;
}

void release(struct kos_spi_device* d)
{
    if (d->cs != KOS_SPI_CS_NONE)
    {
        chip_select_release(d->bus, d->cs);
    }
}

int32_t bus_close(struct kos_spi_bus* b)
{
    stop(b->regs);
    chip_selects_release(b);
    return kos_periph_disable(b->window);
}

}
