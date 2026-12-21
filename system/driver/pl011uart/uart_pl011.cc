// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Arm PL011 backend of <kickos/driver/uart.h>. A chip's regs/pl011.h supplies the register
// layout, kickos::pl011::clock_hz(window) (UARTCLK in Hz, 0 if unknown) and enable(window) (makes
// the registers answer; 0 or a kos_periph_enable refusal), `window` being the place of the PL011's
// device window in the caller's spawn list.
//
// Section numbers cite Arm PrimeCell UART (PL011) TRM, DDI 0183G (r1p5).
//
// The open muxes no pin.
//
// The open may write before its wait: over a transmitter that cannot empty its FIFO as found, it
// stops the channel and restarts the transmitter alone, so a refusal there leaves the channel
// changed.
//
// kos_uart_flush polls FR.BUSY, sleeping between reads: the part raises no interrupt when the
// shifter empties (2.8). Its bound is FIFO_DEPTH + 1 characters at the divisor in place.

#include <kickos/driver/uart.h>
#include <kickos/driver/window.h>

#include <kickos/io/mmio.h>   // r32
#include <kickos/sys.h>       // kos_sleep_for
#include <kickos/sys/errno.h> // KOS_EBADF, KOS_ENOTSUP, KOS_EBUSY, KOS_EPERM

#include <regs/pl011.h>

#include <stdint.h>

namespace
{
    namespace pl011 = kickos::pl011;

    // FE, PE and BE ride their character (Table 3-2). An overrun rides none: only its latch says
    // a byte was lost (2.4.3, 2.8.5).
    constexpr uint32_t INT_RX_ARMED = pl011::INT_RX | pl011::INT_RT | pl011::INT_OE;

    // 16 up to r1p4, 32 from r1p5 (1.2).
    constexpr uint32_t FIFO_DEPTH = 32u;

    // Start, 8 data, parity, 2 stop.
    constexpr uint64_t CHAR_BITS_MAX = 12u;

    constexpr uint64_t NS_PER_SEC = 1000000000ull;

    void txim_set(uintptr_t regs, bool on)
    {
        uint32_t const imsc = r32(regs + pl011::IMSC);
        if (on)
        {
            r32(regs + pl011::IMSC) = imsc | pl011::INT_TX;
            return;
        }
        r32(regs + pl011::IMSC) = imsc & ~pl011::INT_TX;
    }

    bool encode_frame(struct kos_uart_config const* cfg, uint32_t* out_lcr_h)
    {
        if (cfg->data_bits < 5u or cfg->data_bits > 8u)
        {
            return false;
        }
        if (cfg->stop_bits != 1u and cfg->stop_bits != 2u)
        {
            return false;
        }
        uint32_t lcr_h = static_cast<uint32_t>(cfg->data_bits - 5u) << pl011::LCR_H_WLEN_S;
        if (cfg->stop_bits == 2u)
        {
            lcr_h |= pl011::LCR_H_STP2;
        }
        if (cfg->parity == KOS_UART_PARITY_EVEN)
        {
            lcr_h |= pl011::LCR_H_PEN | pl011::LCR_H_EPS;
        }
        else if (cfg->parity == KOS_UART_PARITY_ODD)
        {
            lcr_h |= pl011::LCR_H_PEN;
        }
        else if (cfg->parity != KOS_UART_PARITY_NONE)
        {
            return false;
        }
        *out_lcr_h = lcr_h;
        return true;
    }

    uint64_t divisor_in_place(uintptr_t regs)
    {
        uint32_t const ibrd = r32(regs + pl011::IBRD) & pl011::IBRD_MAX;
        uint32_t const fbrd = r32(regs + pl011::FBRD) & pl011::FBRD_MASK;
        return (static_cast<uint64_t>(ibrd) << 6) | fbrd;
    }

    // 3.3.6: IBRD 0 is no divisor, and a fraction at IBRD 65535 aborts the character.
    bool div_valid(uint64_t div64)
    {
        uint64_t const ibrd = div64 >> 6;
        if (ibrd == 0u or ibrd > pl011::IBRD_MAX)
        {
            return false;
        }
        if (ibrd == pl011::IBRD_MAX and (div64 & pl011::FBRD_MASK) != 0u)
        {
            return false;
        }
        return true;
    }

    // baud = clk / (16 * div64 / 64), rounded down (3.3.6).
    int32_t rate_of(uint32_t clk, uint64_t div64)
    {
        uint64_t const rate = (static_cast<uint64_t>(clk) * 4u) / div64;
        if (rate == 0u)
        {
            return -KOS_ENOTSUP;
        }
        return static_cast<int32_t>(rate);
    }

    // One character at the divisor in place, rounded up; 0 with no valid divisor.
    kos_duration_t char_time(struct kos_uart const* u)
    {
        uint32_t const clk = pl011::clock_hz(u->window);
        uint64_t const div64 = divisor_in_place(u->regs);
        if (clk == 0u or not div_valid(div64))
        {
            return kos_ns(0);
        }
        uint64_t const clocks_x4 = CHAR_BITS_MAX * div64;
        uint64_t const nanoseconds = (clocks_x4 * NS_PER_SEC + 4ull * clk - 1u) / (4ull * clk);
        return kos_ns(static_cast<int64_t>(nanoseconds));
    }

    // The FIFO empties only if enabled, CTS not gating (Table 3-12), no break (Table 3-10) and a
    // divisor set.
    bool transmitter_drains(uintptr_t regs, uint32_t cr, uint32_t lcr_h)
    {
        constexpr uint32_t GATES = pl011::CR_UARTEN | pl011::CR_TXE | pl011::CR_CTSEN;
        return (cr & GATES) == (pl011::CR_UARTEN | pl011::CR_TXE) and (lcr_h & pl011::LCR_H_BRK) == 0u
               and div_valid(divisor_in_place(regs));
    }

    // Uses `div64` only where no divisor is set. The shifter's character completes after the
    // disable (Table 3-12); the LCR_H write latches the divisor (3.3.7).
    void transmitter_restart(struct kos_uart const* u, uint32_t lcr_h, uint64_t div64)
    {
        uintptr_t const regs = u->regs;
        r32(regs + pl011::IMSC) = 0u;
        r32(regs + pl011::CR) = 0u;
        kos_duration_t const ending = char_time(u);
        if (ending.ns != 0)
        {
            kos_sleep_for(ending);
        }
        else
        {
            r32(regs + pl011::IBRD) = static_cast<uint32_t>(div64 >> 6);
            r32(regs + pl011::FBRD) = static_cast<uint32_t>(div64 & pl011::FBRD_MASK);
        }
        r32(regs + pl011::LCR_H) = lcr_h & 0xFFu & ~pl011::LCR_H_BRK;
        r32(regs + pl011::CR) = pl011::CR_UARTEN | pl011::CR_TXE;
    }

    uint32_t fill(uintptr_t regs, unsigned char const* src, uint32_t from, uint32_t n)
    {
        uint32_t i = from;
        while (i < n and (r32(regs + pl011::FR) & pl011::FR_TXFF) == 0u)
        {
            r32(regs + pl011::DR) = src[i];
            i++;
        }
        return i;
    }
}

extern "C"
{

int32_t kos_uart_open_window(struct kos_uart* u, uint32_t window, char const*,
                             struct kos_uart_config const* cfg)
{
    u->regs = 0u;
    int32_t const bad_cfg = kos_uart_cfg_check(cfg);
    if (bad_cfg != 0)
    {
        return bad_cfg;
    }
    uintptr_t const regs = kos_device_window_regs(window);
    if (regs == 0u)
    {
        return -KOS_EBADF;
    }
    uint32_t frame = 0u;
    if (not encode_frame(cfg, &frame))
    {
        return -KOS_ENOTSUP;
    }

    uint32_t const clk = pl011::clock_hz(window);
    if (clk == 0u)
    {
        return -KOS_ENOTSUP;
    }
    int32_t const enabled = pl011::enable(window);
    if (enabled != 0)
    {
        return enabled;
    }
    uint64_t div64 = 0u;
    if (cfg->baud != 0u)
    {
        div64 = (static_cast<uint64_t>(clk) * 4u + cfg->baud / 2u) / cfg->baud;
    }
    else
    {
        div64 = divisor_in_place(regs);
    }
    if (not div_valid(div64))
    {
        return -KOS_ENOTSUP;
    }
    int32_t const rate = rate_of(clk, div64);
    if (rate < 0)
    {
        return rate;
    }

    // BUSY stays set over a queued byte even with the transmitter stopped (Table 3-4). Do not
    // rely on an LCR_H write to flush the FIFO: 3.3.8 says it does, 2.4.3 says it does not.
    struct kos_uart found = {regs, static_cast<uint16_t>(window), nullptr};
    if (kos_uart_drained(&found) != 0)
    {
        uint32_t const cr = r32(regs + pl011::CR);
        uint32_t const lcr_h = r32(regs + pl011::LCR_H);
        if (not transmitter_drains(regs, cr, lcr_h))
        {
            transmitter_restart(&found, lcr_h, div64);
        }
        if (kos_uart_flush(&found) != 0)
        {
            return -KOS_EBUSY;
        }
    }

    r32(regs + pl011::IMSC) = 0u;
    r32(regs + pl011::CR) = 0u;
    r32(regs + pl011::DMACR) = 0u;
    // A character under way completes after the disable, and the divisor and LCR_H must not move
    // meanwhile (Table 3-12, 3.3.7). A channel found stopped may be mid-character with no flag.
    kos_duration_t const ending = char_time(&found);
    if (ending.ns != 0)
    {
        kos_sleep_for(ending);
    }

    // The divisor latches on the LCR_H write (3.3.7). FEN is set by the second write (3.3.8).
    r32(regs + pl011::IBRD) = static_cast<uint32_t>(div64 >> 6);
    r32(regs + pl011::FBRD) = static_cast<uint32_t>(div64 & pl011::FBRD_MASK);
    r32(regs + pl011::LCR_H) = frame;
    r32(regs + pl011::LCR_H) = frame | pl011::LCR_H_FEN;
    r32(regs + pl011::IFLS) = pl011::IFLS_RX_1_8 | pl011::IFLS_TX_1_2;

    // Absolute store: clears a previous holder's CTSEN, RTSEN, LBE and SIREN.
    r32(regs + pl011::CR) = pl011::CR_RUN;

    // Bytes held before this open are not counted. Clear first, as kos_uart_read does.
    r32(regs + pl011::ICR) = pl011::INT_ALL;
    for (uint32_t i = 0; i < FIFO_DEPTH and (r32(regs + pl011::FR) & pl011::FR_RXFE) == 0u; i++)
    {
        (void)static_cast<uint32_t>(r32(regs + pl011::DR));
    }
    // An overrun up to here is not counted: no counter is bound yet.
    r32(regs + pl011::ICR) = pl011::INT_OE;

    u->regs = regs;
    u->window = static_cast<uint16_t>(window);
    u->stats = cfg->stats;
    r32(regs + pl011::IMSC) = INT_RX_ARMED;
    return rate;
}

uint32_t kos_uart_read(struct kos_uart* u, unsigned char* dst, uint32_t n)
{
    // Clear before the drain, and only what was seen: clearing after would lose the receive
    // timeout of a byte that arrived since (2.8.4).
    uint32_t const latched = r32(u->regs + pl011::RIS) & (pl011::INT_RT | pl011::INT_OE);
    if (latched != 0u)
    {
        r32(u->regs + pl011::ICR) = latched;
    }
    // Count an overrun at its latch, not at DR.OE: no further character may follow (2.4.3).
    uint32_t lost = 0;
    if ((latched & pl011::INT_OE) != 0u)
    {
        lost++;
    }

    uint32_t got = 0;
    for (uint32_t seen = 0; seen < n and (r32(u->regs + pl011::FR) & pl011::FR_RXFE) == 0u; seen++)
    {
        uint32_t const dr = r32(u->regs + pl011::DR);
        // A break is one zero character tagged BE (Table 3-2).
        if ((dr & (pl011::DR_FE | pl011::DR_BE)) != 0u)
        {
            kos_counter_increment(&u->stats->rx_framing, 1u);
        }
        if ((dr & pl011::DR_PE) != 0u and (dr & pl011::DR_BE) == 0u)
        {
            kos_counter_increment(&u->stats->rx_parity, 1u);
        }
        if ((dr & (pl011::DR_PE | pl011::DR_FE | pl011::DR_BE)) != 0u)
        {
            continue;
        }
        dst[got] = static_cast<unsigned char>(dr & 0xFFu);
        got++;
    }
    // An overrun latched during the drain keeps the line asserted over an empty FIFO.
    if ((r32(u->regs + pl011::RIS) & pl011::INT_OE) != 0u)
    {
        r32(u->regs + pl011::ICR) = pl011::INT_OE;
        lost++;
    }
    kos_counter_increment(&u->stats->rx_dropped, lost);
    kos_counter_increment(&u->stats->rx_bytes, got);
    return got;
}

uint32_t kos_uart_write(struct kos_uart* u, unsigned char const* src, uint32_t n)
{
    uint32_t i = fill(u->regs, src, 0u, n);
    if (i == n)
    {
        // An idle transmitter is at or below its level: TXIM left armed storms the line.
        txim_set(u->regs, false);
        return i;
    }
    // TXINTR fires on a descent through the level, not on the level (2.8.3). Arm before the
    // refusal that ends the call: a full FIFO guarantees a descent still to come.
    txim_set(u->regs, true);
    i = fill(u->regs, src, i, n);
    if (i == n)
    {
        txim_set(u->regs, false);
    }
    return i;
}

// BUSY covers the FIFO and the shifter, stop bits included (Table 3-4).
int32_t kos_uart_drained(struct kos_uart* u)
{
    if ((r32(u->regs + pl011::FR) & pl011::FR_BUSY) == 0u)
    {
        return 0;
    }
    return -KOS_EBUSY;
}

int32_t kos_uart_flush(struct kos_uart* u)
{
    if (kos_uart_drained(u) == 0)
    {
        return 0;
    }
    kos_duration_t const step = char_time(u);
    // With no divisor nothing shifts (3.3.6).
    if (step.ns == 0)
    {
        return -KOS_EBUSY;
    }
    // Each sleep is one character, so FIFO_DEPTH + 1 sleeps empty the FIFO and the shifter.
    for (uint32_t i = 0; i <= FIFO_DEPTH; i++)
    {
        kos_sleep_for(step);
        if (kos_uart_drained(u) == 0)
        {
            return 0;
        }
    }
    return -KOS_EBUSY;
}

// The shifter's character completes after the disable; the FIFO behind it stays (Table 3-12).
int32_t kos_uart_close(struct kos_uart* u)
{
    if (u->regs == 0u)
    {
        return 0;
    }
    r32(u->regs + pl011::IMSC) = 0u;
    r32(u->regs + pl011::CR) = 0u;
    u->regs = 0u;
    return 0;
}

}
