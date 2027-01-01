// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The K64F DSPI engine of the SPI class (../front/spi_engine.h): the block bring-up plus the
// polled full-duplex FIFO engine, for a thread that ALREADY HOLDS the DSPI register window and the
// window of each port a chip select is on, and whose task holds the pins the board file wires to
// that DSPI, which the open muxes.
//
// CHIP SELECT IS A SOFTWARE GPIO, NOT hardware PCS: DSPI's CONT/PCS model has no zero-clock CS
// deassert, so releasing hardware PCS0 clocked a trailing dummy byte that corrupted
// length-sensitive LAN9252 mailbox writes. A device's `cs` names one of the board device's
// chip selects, each a handle of the GPIO class, whose set and clear are one store.
//
// The module rests stopped (RM 50.4.1) with both FIFOs empty, and runs only while a transfer or a transaction
// holds the bus.
//
// THE BOUND of a controller that stopped: KICKOS_POLL_SPIN_MAX polls and one for each bus clock of a frame in
// which no byte came, then as many for the module to stop. After a transfer that failed, the next one first
// waits as long for the module to stop, with every chip select released.
//
// Register addresses / bit fields are clean-room from the K64 Sub-Family Reference Manual;
// "RM ch.NN" are its printed chapters.

#include "../front/spi_engine.h"

#include <kickos/driver/board_lookup.h>
#include <kickos/driver/gpio.h>
#include <kickos/driver/spi.h>
#include <kickos/driver/window.h> // kos_device_block_regs, kos_device_window_at

#include <kickos/chip_mmap.h>
#include <kickos/io/mmio.h>       // r32
#include <kickos/poll_bound.h>    // KICKOS_POLL_SPIN_MAX
#include <kickos/sys.h>           // kos_periph_enable/disable, kos_periph_clock_hz, kos_pinmux_set
#include <kickos/sys/errno.h>     // KOS_EINVAL, KOS_ENOENT, KOS_ENOTSUP, KOS_EIO
#include <kickos/sys/table.h> // KOS_TABLE_NONE

#include <board_devices.h>
#include <kickos/chip_limits.h>
#include <dspi_class.h> // shared DSPI RX-FIFO fill-level read

#include <stdint.h>

namespace
{
    namespace board = kickos::mk64f::board;
    namespace mmap = kickos::mk64f::mmap;

    board::device const* row_over(char const* device)
    {
        return kickos::driver::board_device_over(board::devices, board::device_count, device);
    }

    board::device const* row_of(struct kos_spi_bus const* b)
    {
        return static_cast<board::device const*>(b->board);
    }

    uintptr_t gpio_port(uint32_t pin)
    {
        return mmap::GPIOA_BASE + (pin / KICKOS_CHIP_PORT_PINS) * mmap::GPIO_STRIDE;
    }

    // The handle of a chip select chip_selects_open opened. The window is at its physical address,
    // no unit of this chip translating.
    struct kos_gpio chip_select(uint32_t pin)
    {
        struct kos_gpio g = {};
        g.regs = gpio_port(pin);
        g.mask = 1u << (pin % KICKOS_CHIP_PORT_PINS);
        return g;
    }

    // Glitch-free ahead of the DSPI config only because CTAR0 resets to CPOL=0, the pins' idle
    // level.
    int32_t pins_mux(board::device const* bus)
    {
        for (uint32_t k = 0u; k < bus->pin_count; k++)
        {
            board::device_pin const& pin = bus->pins[k];
            int const rc = kos_pinmux_set(pin.pin, pin.select);
            if (rc != 0)
            {
                return rc;
            }
        }
        return 0;
    }

    // Each chip select an output that starts released, so no device of the bus is selected. One an
    // earlier open left driven stays so.
    int32_t chip_selects_open(board::device const* bus)
    {
        struct kos_gpio_mode released = {};
        released.direction = KOS_GPIO_OUTPUT;
        released.level = 1u;
        for (uint32_t k = 0u; k < bus->chip_select_count; k++)
        {
            kos_pin_t const pin = bus->chip_selects[k].pin;
            uint32_t const place = kos_device_window_at(gpio_port(pin));
            if (place == KOS_TABLE_NONE)
            {
                return -KOS_EACCES;
            }
            struct kos_gpio cs;
            int32_t const rc = kos_gpio_open_window(&cs, place, &pin, 1u, &released);
            if (rc != 0)
            {
                return rc;
            }
        }
        return 0;
    }

    // DSPI register offsets within the granted window (RM ch.50).
    constexpr uintptr_t MCR_OFFSET = 0x00u;
    constexpr uintptr_t CTAR0_OFFSET = 0x0Cu;
    constexpr uintptr_t SR_OFFSET = 0x2Cu;
    constexpr uintptr_t PUSHR_OFFSET = 0x34u;
    constexpr uintptr_t POPR_OFFSET = 0x38u;
    constexpr uint32_t REGS_EXTENT = POPR_OFFSET + 4u; // the last register this engine reaches

    constexpr uint32_t MCR_MSTR = 1u << 31;
    constexpr uint32_t MCR_CLR_TXF = 1u << 11;
    constexpr uint32_t MCR_CLR_RXF = 1u << 10;
    constexpr uint32_t MCR_HALT = 1u << 0;

    constexpr uint32_t SR_TXRXS = 1u << 30; // the module is in its Running state (RM 50.3.5)

    // CTAR0 (RM 50.3.2). DBR b31 doubles the rate; FMSZ[30:27] = word_bits - 1; CPOL b26 /
    // CPHA b25 / LSBFE b24; the bus clock is divided by PBR[17:16] * BR[3:0].
    constexpr uint32_t CTAR_DBR = 1u << 31;
    constexpr uint32_t CTAR_CPOL = 1u << 26;
    constexpr uint32_t CTAR_CPHA = 1u << 25;
    constexpr uint32_t CTAR_LSBFE = 1u << 24;
    constexpr unsigned CTAR_FMSZ_SHIFT = 27u;
    constexpr unsigned CTAR_PBR_SHIFT = 16u;
    // The three delays (RM 50.3.3): PCS-to-SCK, after-SCK and between frames, each a prescaler
    // field of 1/3/5/7 times a scaler field of 2^(n+1) bus clocks.
    constexpr unsigned CTAR_PCSSCK_SHIFT = 22u;
    constexpr unsigned CTAR_PASC_SHIFT = 20u;
    constexpr unsigned CTAR_PDT_SHIFT = 18u;
    constexpr unsigned CTAR_CSSCK_SHIFT = 12u;
    constexpr unsigned CTAR_ASC_SHIFT = 8u;
    constexpr unsigned CTAR_DT_SHIFT = 4u;
    constexpr uint32_t DELAY_PRESCALE[4] = {1u, 3u, 5u, 7u};

    // PUSHR (RM 50.3.7, master): TXDATA[15:0], CTAS=0, no PCS/CONT, no EOQ.

    // DSPI FIFO depths (RM ch.50): 4-entry TX and RX.
    constexpr uint32_t TX_FIFO_DEPTH = 4u;
    constexpr uint32_t RX_FIFO_DEPTH = 4u;

    // PBR prescaler encodings (CTAR[17:16]) and BR scaler encodings (CTAR[3:0]).
    constexpr uint32_t PBR_DIV[4] = {2u, 3u, 5u, 7u};
    constexpr uint32_t BR_DIV[16] = {2u,   4u,   6u,    8u,    16u,   32u,    64u,    128u,
                                     256u, 512u, 1024u, 2048u, 4096u, 8192u, 16384u, 32768u};

    // The one frame size this engine clocks. The class buffer is one byte per frame, so a
    // wider FMSZ would leave the top bits of every frame unsourced.
    constexpr uint8_t FRAME_WORD_BITS = 8u;

    // A read of the clock is a system call, and a poll a few register reads. So a transfer may run this many
    // polls past its deadline.
    constexpr uint32_t POLLS_PER_CLOCK_READ = 256u;

    // kos_spi_device.prog slots. PROG_CS is a GPIO chip select's pin.
    constexpr unsigned PROG_CTAR = 0u;
    constexpr unsigned PROG_CS = 1u;

    uint32_t delay_bus_clocks(uint32_t ctar, unsigned prescale_shift, unsigned scale_shift)
    {
        return DELAY_PRESCALE[(ctar >> prescale_shift) & 0x3u]
               * (2u << ((ctar >> scale_shift) & 0xFu));
    }

    // The bus clocks one frame takes under a CTAR word: FMSZ+1 bits of PBR * BR / (1 + DBR)
    // each, plus its three delays.
    uint32_t frame_bus_clocks(uint32_t ctar)
    {
        uint32_t const pbr = PBR_DIV[(ctar >> CTAR_PBR_SHIFT) & 0x3u];
        uint32_t const br = BR_DIV[ctar & 0xFu];
        uint32_t const bits = ((ctar >> CTAR_FMSZ_SHIFT) & 0xFu) + 1u;
        uint32_t clocks = bits * pbr * br;
        if ((ctar & CTAR_DBR) != 0u)
        {
            clocks /= 2u;
        }
        clocks += delay_bus_clocks(ctar, CTAR_PCSSCK_SHIFT, CTAR_CSSCK_SHIFT);
        clocks += delay_bus_clocks(ctar, CTAR_PASC_SHIFT, CTAR_ASC_SHIFT);
        clocks += delay_bus_clocks(ctar, CTAR_PDT_SHIFT, CTAR_DT_SHIFT);
        return clocks;
    }

    // A frame that never completes (the module disabled or its clock stopped, a received byte lost) is given up
    // once this many polls moved nothing. The frame term is a healthy frame's whole length in bus clocks, delays
    // included, and a poll costs at least one bus clock, so the bound outlasts that frame whatever the divider
    // pair and delays programmed.
    uint32_t stall_polls(uint32_t ctar)
    {
        return KICKOS_POLL_SPIN_MAX + frame_bus_clocks(ctar);
    }

    // Leaves the module stopped with both FIFOs empty, or answers false. HALT takes effect at the end of the frame
    // in the shifter, whose byte still reaches the RX FIFO, and until then no other bit of MCR but MDIS may change
    // (RM 50.3.1, 50.4.1). MDIS stays clear, so that the window can be read.
    bool stop(uintptr_t win)
    {
        r32(win + MCR_OFFSET) = MCR_MSTR | MCR_HALT;
        uint32_t left = stall_polls(r32(win + CTAR0_OFFSET));
        while ((r32(win + SR_OFFSET) & SR_TXRXS) != 0u)
        {
            if (left == 0u)
            {
                return false;
            }
            left--;
        }
        r32(win + MCR_OFFSET) = MCR_MSTR | MCR_CLR_TXF | MCR_CLR_RXF | MCR_HALT;
        return true;
    }

    // The rate a CTAR word produces off `f_periph`: f * (1 + DBR) / (PBR * BR).
    uint32_t ctar_rate(uint32_t f_periph, uint32_t ctar)
    {
        uint32_t const pbr = PBR_DIV[(ctar >> CTAR_PBR_SHIFT) & 0x3u];
        uint32_t const br = BR_DIV[ctar & 0xFu];
        uint32_t mult = 1u;
        if ((ctar & CTAR_DBR) != 0u)
        {
            mult = 2u;
        }
        return (f_periph * mult) / (pbr * br);
    }

    // The CTAR baud fields for the FASTEST rate not exceeding `hz`. A `hz` below the slowest
    // pair keeps that pair, so the caller sees a rate ABOVE its request and must refuse it.
    // Every single rate is tried before a doubled one, which must beat it: DBR skews the duty
    // cycle at an odd prescaler (RM Table 50-2). A served bus runs this for every transfer, so each
    // prescaler takes one rate alone, of the smallest scaler that is enough.
    uint32_t derive_baud_fields(uint32_t f_periph, uint32_t hz)
    {
        uint32_t best_rate = 0u;
        uint32_t best = (3u << CTAR_PBR_SHIFT) | 15u; // slowest pair, /7 and /32768
        for (uint32_t dbr = 0u; dbr < 2u; dbr++)
        {
            // rate <= hz exactly where PBR * BR is above this
            uint32_t const above = static_cast<uint32_t>((static_cast<uint64_t>(f_periph) * (1u + dbr))
                                                         / (static_cast<uint64_t>(hz) + 1u));
            for (uint32_t p = 0u; p < 4u; p++)
            {
                uint32_t const scaler = above / PBR_DIV[p];
                uint32_t b = 0u;
                while (b < 15u and BR_DIV[b] <= scaler)
                {
                    b++;
                }
                uint32_t const fields = (dbr * CTAR_DBR) | (p << CTAR_PBR_SHIFT) | b;
                uint32_t const rate = ctar_rate(f_periph, fields);
                if (rate <= hz and rate > best_rate)
                {
                    best_rate = rate;
                    best = fields;
                }
            }
        }
        return best;
    }

    void cs_assert(struct kos_spi_device const* d)
    {
        if (d->cs != KOS_SPI_CS_NONE)
        {
            struct kos_gpio const cs = chip_select(d->prog[PROG_CS]);
            kos_gpio_clear(&cs, cs.mask);
        }
    }

    void chip_selects_release(struct kos_spi_bus const* b)
    {
        for (uint32_t k = 0u; row_of(b) != nullptr and k < row_of(b)->chip_select_count; k++)
        {
            struct kos_gpio const cs = chip_select(row_of(b)->chip_selects[k].pin);
            kos_gpio_set(&cs, cs.mask);
        }
    }

    void cs_release(struct kos_spi_device const* d)
    {
        if (d->cs != KOS_SPI_CS_NONE)
        {
            struct kos_gpio const cs = chip_select(d->prog[PROG_CS]);
            kos_gpio_set(&cs, cs.mask);
        }
    }
}

namespace kickos::spi::engine
{

int32_t bus_open_window(struct kos_spi_bus* b, uint32_t window, char const* device,
                        struct kos_spi_bus_config const*)
{
    uintptr_t const regs = kos_device_block_regs(window, REGS_EXTENT);
    if (regs == 0u)
    {
        return -KOS_EBADF;
    }
    board::device const* row = nullptr;
    if (device != nullptr)
    {
        row = row_over(device);
        if (row == nullptr)
        {
            return -KOS_ENOENT;
        }
        // Released ahead of the bus's own pins, so no device sees them move while it is selected.
        int32_t rc = chip_selects_open(row);
        if (rc == 0)
        {
            rc = pins_mux(row);
        }
        if (rc != 0)
        {
            return rc;
        }
    }

    // Until this returns, the window reads supervisor-only and the block is unclocked: it
    // ungates SPI0 and clears DSPI0's AIPS0 slot 44 SP bit (RM 20.2).
    int32_t const enabled = kos_periph_enable(window);
    if (enabled != 0)
    {
        return enabled;
    }
    // MCR resets to 0x0000_4001 (MDIS=1, HALT=1), and a driver that died may have left a frame in the shifter.
    // CTAR0 keeps its value until a transfer rewrites it from the named device's profile.
    if (not stop(regs))
    {
        (void)kos_periph_disable(window);
        return -KOS_EIO;
    }
    b->regs = regs;
    b->window = static_cast<uint16_t>(window);
    b->board = row;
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

    uint8_t bits = cfg->word_bits;
    if (bits == 0u)
    {
        bits = FRAME_WORD_BITS;
    }
    if (bits != FRAME_WORD_BITS)
    {
        return -KOS_ENOTSUP;
    }

    uint32_t cs = 0u;
    if (cfg->cs != KOS_SPI_CS_NONE)
    {
        board::device const* const bus = row_of(b);
        if (bus == nullptr or cfg->cs >= bus->chip_select_count)
        {
            return -KOS_ENOTSUP; // a chip select the board file does not wire to this DSPI
        }
        cs = bus->chip_selects[cfg->cs].pin;
    }

    if (cfg->hz == 0u)
    {
        // CTAR0 holds the last transferred slot's profile, so a rate read back would be another
        // device's.
        return -KOS_EINVAL;
    }
    uint32_t f = kos_periph_clock_hz(b->window);
    if (f == 0u)
    {
        return -KOS_ENOTSUP; // no branch-clock oracle for this block: the rate is unknowable
    }

    uint32_t ctar = (static_cast<uint32_t>(bits - 1u) & 0xFu) << CTAR_FMSZ_SHIFT;
    if ((cfg->mode & KOS_BUS_MODE_CPOL) != 0u)
    {
        ctar |= CTAR_CPOL;
    }
    if ((cfg->mode & KOS_BUS_MODE_CPHA) != 0u)
    {
        ctar |= CTAR_CPHA;
    }
    if ((cfg->mode & KOS_BUS_MODE_LSB_FIRST) != 0u)
    {
        ctar |= CTAR_LSBFE;
    }

    ctar |= derive_baud_fields(f, cfg->hz);
    uint32_t const rate = ctar_rate(f, ctar);
    if (rate == 0u)
    {
        return -KOS_ENOTSUP;
    }
    if (rate > cfg->hz)
    {
        // The divider cannot reach that low, and clocking the device faster than it asked is
        // not a rounding difference.
        return -KOS_ENOTSUP;
    }

    d->bus = b;
    d->hz = rate;
    d->prog[PROG_CTAR] = ctar;
    d->prog[PROG_CS] = cs;
    d->cs = cfg->cs;
    d->mode = cfg->mode;
    d->word_bits = bits;
    d->rsv = 0u;
    return static_cast<int32_t>(rate);
}

int32_t select(struct kos_spi_device* d)
{
    uintptr_t const win = d->bus->regs;
    // CTAR0 is written only while the module is stopped. SCK idles at the PREVIOUS profile's CPOL, so a
    // CPOL=1 device sees one idle-level change before its own CS asserts.
    bool const stopped = stop(win);
    // A thread that ended in a transfer left its own asserted. Its device gets its last byte whole.
    chip_selects_release(d->bus);
    if (not stopped)
    {
        return -KOS_EIO;
    }
    r32(win + CTAR0_OFFSET) = d->prog[PROG_CTAR];
    r32(win + MCR_OFFSET) = MCR_MSTR; // release HALT -> RUNNING
    cs_assert(d);
    return 0;
}

int32_t clock(struct kos_spi_device* d, unsigned char const* tx, unsigned char* rx, uint32_t len,
              kos_monotonic_t until, bool)
{
    uintptr_t const win = d->bus->regs;
    uint32_t const bound = stall_polls(d->prog[PROG_CTAR]);

    // Drain FIRST: the 4-deep RX FIFO must never overflow, or the dropped byte stalls this
    // loop. Push only while fewer than RX_FIFO_DEPTH bytes are IN FLIGHT (TX FIFO + shifter +
    // RX FIFO), so a completed frame always has a free RX slot.
    uint32_t pushed = 0u;
    uint32_t popped = 0u;
    uint32_t idle = 0u;
    uint32_t polls = 0u;
    while (popped < len)
    {
        if (until.ns != KOS_NEVER.ns and polls % POLLS_PER_CLOCK_READ == 0u
            and until.ns <= kos_monotonic_now().ns)
        {
            return -KOS_ETIMEDOUT;
        }
        polls++;
        bool moved = false;
        if (kickos::mk64f::driver::dspi_rx_count(win) > 0u)
        {
            byte_in(rx, popped, r32(win + POPR_OFFSET));
            popped++;
            moved = true;
        }
        if (pushed < len and (pushed - popped) < RX_FIFO_DEPTH
            and ((r32(win + SR_OFFSET) >> 12) & 0xFu) < TX_FIFO_DEPTH)
        {
            r32(win + PUSHR_OFFSET) = byte_out(tx, pushed);
            pushed++;
            moved = true;
        }
        if (moved)
        {
            idle = 0u;
        }
        else
        {
            idle++;
            if (idle >= bound)
            {
                return -KOS_EIO;
            }
        }
    }

    return 0;
}

void release(struct kos_spi_device* d)
{
    // The last byte received may still have a clock edge to come. A stopped module has none.
    (void)stop(d->bus->regs);
    cs_release(d);
}

int32_t bus_close(struct kos_spi_bus* b)
{
    (void)stop(b->regs);
    chip_selects_release(b);
    // Last: every register access above needs the slot open.
    return kos_periph_disable(b->window);
}

}
