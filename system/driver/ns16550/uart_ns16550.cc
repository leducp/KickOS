// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The 16550 backend of <kickos/driver/uart.h>; see uart_ns16550.h.
//
// kos_uart.engine_word holds the divisor: a flush cannot ask the part for it, whose LCR may be closed.
//
// Nothing here reads IIR: that read drops a pending transmit-empty interrupt (Table 5), so one
// taken between its raise and its service would lose the wake.

#include <kickos/driver/uart.h>

#include "../front/uart_engine.h"
#include "../front/uart_pins.h"

#include <kickos/sys.h>       // kos_sleep_for
#include <kickos/sys/errno.h> // KOS_EBADF, KOS_ENOTSUP, KOS_EBUSY

#include "uart_ns16550.h"

#include <stdint.h>

namespace
{
    namespace ns = kickos::ns16550;

    // Section 8.5.1: any divisor from 2 to 2^16 - 1.
    constexpr uint32_t DIVISOR_MIN = 2u;
    constexpr uint32_t DIVISOR_MAX = 0xFFFFu;

    constexpr uint32_t LSR_TAGS = ns::LSR_PE | ns::LSR_FE | ns::LSR_BI;

    bool encode_frame(struct kos_uart_config const* cfg, uint32_t* out_lcr)
    {
        if (cfg->data_bits < 5u or cfg->data_bits > 8u)
        {
            return false;
        }
        uint32_t lcr = cfg->data_bits - 5u;
        if (cfg->stop_bits == 2u)
        {
            if (cfg->data_bits == 5u)
            {
                return false; // STB at a 5-bit word frames 1.5 stop bits (8.6.2)
            }
            lcr |= ns::LCR_STB;
        }
        else if (cfg->stop_bits != 1u)
        {
            return false;
        }
        if (cfg->parity == KOS_UART_PARITY_EVEN)
        {
            lcr |= ns::LCR_PEN | ns::LCR_EPS;
        }
        else if (cfg->parity == KOS_UART_PARITY_ODD)
        {
            lcr |= ns::LCR_PEN;
        }
        else if (cfg->parity == KOS_UART_PARITY_MARK)
        {
            lcr |= ns::LCR_PEN | ns::LCR_STICK;
        }
        else if (cfg->parity == KOS_UART_PARITY_SPACE)
        {
            lcr |= ns::LCR_PEN | ns::LCR_EPS | ns::LCR_STICK;
        }
        else if (cfg->parity != KOS_UART_PARITY_NONE)
        {
            return false;
        }
        *out_lcr = lcr;
        return true;
    }

#if KICKOS_NS16550_LCR_NEEDS_IDLE
    // The rate in place cannot be read before LCR opens, so these waits are bounded by the slowest
    // one: a character of the longest frame at DIVISOR_MAX, for each FIFO place and the shifter.
    constexpr uint32_t IDLE_STEPS_PER_S = 1000u;
    constexpr uint32_t IDLE_STEPS = static_cast<uint32_t>(
        (ns::TX_FIFO_DEPTH + 1u) * 12ull * 16u * DIVISOR_MAX * IDLE_STEPS_PER_S / ns::CLOCK_HZ + 1u);

    void idle_step(void)
    {
        kos_sleep_for(kos_ms(1000u / IDLE_STEPS_PER_S));
    }

    // The transmitter drained: the loopback lcr_set needs holds its pin at mark.
    bool tx_drain(uintptr_t regs)
    {
        for (uint32_t steps = 0; (ns::rd(regs, ns::REG_LSR) & ns::LSR_TEMT) == 0u; steps++)
        {
            if (steps == IDLE_STEPS)
            {
                return false;
            }
            idle_step();
        }
        return true;
    }

    // Needs the loopback, and the transmitter drained. The idle check does not replace the read back:
    // a start bit already in the receiver makes the part busy after it. The receive FIFO is reset and
    // not read, RBR being the divisor while DLAB is set.
    bool lcr_set(uintptr_t regs, uint32_t value)
    {
        for (uint32_t steps = 0; steps < IDLE_STEPS; steps++)
        {
            if ((ns::rd(regs, ns::REG_USR) & ns::USR_BUSY) == 0u)
            {
                ns::wr(regs, ns::REG_LCR, value);
                if (ns::rd(regs, ns::REG_LCR) == value)
                {
                    return true;
                }
            }
            // Clears the interrupt of a write the part dropped.
            (void)ns::rd(regs, ns::REG_USR);
            ns::wr(regs, ns::REG_FCR, ns::FCR_ENABLE | ns::FCR_RX_RESET);
            idle_step();
        }
        return false;
    }

    // Takes the receiver off its pin until the caller's store to MCR.
    uint32_t loopback_enter(uintptr_t regs)
    {
        uint32_t const mcr = ns::rd(regs, ns::REG_MCR);
        ns::wr(regs, ns::REG_MCR, mcr | ns::MCR_LOOP);
        return mcr;
    }

    void loopback_leave(uintptr_t regs, uint32_t mcr)
    {
        ns::wr(regs, ns::REG_MCR, mcr);
    }
#else
    bool tx_drain(uintptr_t)
    {
        return true;
    }

    uint32_t loopback_enter(uintptr_t)
    {
        return 0;
    }

    void loopback_leave(uintptr_t, uint32_t) {}

    bool lcr_set(uintptr_t regs, uint32_t value)
    {
        ns::wr(regs, ns::REG_LCR, value);
        return true;
    }
#endif

    bool read_divisor(uintptr_t regs, uint32_t* out)
    {
        uint32_t const lcr = ns::rd(regs, ns::REG_LCR);
        if (not lcr_set(regs, lcr | ns::LCR_DLAB))
        {
            return false;
        }
        uint32_t const high = ns::rd(regs, ns::REG_DLM);
        uint32_t const divisor = (high << 8) | (ns::rd(regs, ns::REG_DLL) & 0xFFu);
        *out = divisor & DIVISOR_MAX;
        return lcr_set(regs, lcr);
    }

    // Leaves LCR as `frame`, DLAB clear.
    bool write_divisor_and_frame(uintptr_t regs, uint32_t divisor, uint32_t frame)
    {
        if (not lcr_set(regs, frame | ns::LCR_DLAB))
        {
            return false;
        }
        ns::wr(regs, ns::REG_DLL, divisor & 0xFFu);
        ns::wr(regs, ns::REG_DLM, divisor >> 8);
        return lcr_set(regs, frame);
    }

    int32_t rate_of(uint32_t clk, uint32_t divisor)
    {
        if (divisor < DIVISOR_MIN)
        {
            return -KOS_ENOTSUP;
        }
        uint64_t const rate = clk / (16ull * divisor);
        if (rate == 0u or rate > static_cast<uint64_t>(INT32_MAX))
        {
            return -KOS_ENOTSUP;
        }
        return static_cast<int32_t>(rate);
    }

    // EVERY LSR READ GOES THROUGH HERE: the read clears OE, PE, FE and BI (8.6.3). PE, FE and BI
    // tag the character at the top of the receive FIFO, which leaves with its tag: `*dropped`.
    // A break is one zero character tagged BI: dropped as a framing error.
    uint32_t line_status(struct kos_uart* u, bool* dropped)
    {
        uint32_t const lsr = ns::rd(u->regs, ns::REG_LSR);
        *dropped = false;
        if ((lsr & ns::LSR_OE) != 0u)
        {
            kos_counter_increment(&u->stats->rx_dropped, 1u);
        }
        if ((lsr & LSR_TAGS) == 0u)
        {
            return lsr;
        }
        if ((lsr & (ns::LSR_FE | ns::LSR_BI)) != 0u)
        {
            kos_counter_increment(&u->stats->rx_framing, 1u);
        }
        if ((lsr & ns::LSR_PE) != 0u and (lsr & ns::LSR_BI) == 0u)
        {
            kos_counter_increment(&u->stats->rx_parity, 1u);
        }
        if ((lsr & ns::LSR_DR) != 0u)
        {
            (void)ns::rd(u->regs, ns::REG_RBR);
            *dropped = true;
        }
        return lsr;
    }


    void tx_int_set(uintptr_t regs, bool on)
    {
        uint32_t const ier = ns::rd(regs, ns::REG_IER);
        if (on)
        {
            ns::wr(regs, ns::REG_IER, ier | ns::IER_ETBEI);
            return;
        }
        ns::wr(regs, ns::REG_IER, ier & ~ns::IER_ETBEI);
    }
}

namespace kickos::uart::engine
{

int32_t open_window(struct kos_uart* u, uint32_t window, char const* device,
                    struct kos_uart_config const* cfg)
{
    struct kos_uart found;
    int32_t const bad = kickos::driver::front::uart_open_begin(u, window, cfg, &found);
    if (bad != 0)
    {
        return bad;
    }
    uintptr_t const regs = found.regs;
    uint32_t frame = 0;
    if (not encode_frame(cfg, &frame))
    {
        return -KOS_ENOTSUP;
    }

    constexpr uint32_t clk = ns::CLOCK_HZ;
    uint32_t divisor = 0;
    if (cfg->baud != 0u)
    {
        uint64_t const per_bit = 16ull * cfg->baud;
        uint64_t const nearest = (clk + per_bit / 2u) / per_bit;
        if (nearest < DIVISOR_MIN or nearest > DIVISOR_MAX)
        {
            return -KOS_ENOTSUP;
        }
        divisor = static_cast<uint32_t>(nearest);
    }
    if (not tx_drain(regs))
    {
        return -KOS_EBUSY;
    }
    uint32_t const mcr = loopback_enter(regs);
    uint32_t in_place = 0;
    if (not read_divisor(regs, &in_place))
    {
        loopback_leave(regs, mcr);
        return -KOS_EBUSY;
    }
    if (cfg->baud == 0u)
    {
        divisor = in_place;
    }
    // Ahead of the wait: a stopped baud generator never drains its transmitter.
    int32_t const rate = rate_of(clk, divisor);
    if (rate < 0)
    {
        loopback_leave(regs, mcr);
        return rate;
    }

    // What the open reads off LSR belongs to whoever ran before: counted nowhere.
    struct kos_uart_stats before = {};
    found.stats = &before;
    found.engine_word = static_cast<uint16_t>(in_place);
    if (flush(&found) != 0)
    {
        loopback_leave(regs, mcr);
        return -KOS_EBUSY;
    }

    int32_t const routed = kickos::driver::front::uart_pins_route(device);
    if (routed != 0)
    {
        loopback_leave(regs, mcr);
        return routed;
    }

    // No source is armed until the channel below is configured.
    ns::wr(regs, ns::REG_IER, 0);
    if (not write_divisor_and_frame(regs, divisor, frame))
    {
        loopback_leave(regs, mcr);
        return -KOS_EBUSY;
    }
    ns::wr(regs, ns::REG_FCR, ns::FCR_ENABLE | ns::FCR_RX_RESET | ns::FCR_TX_RESET);
#if KICKOS_NS16550_LCR_NEEDS_IDLE
    // Clears a character timeout the FIFO reset leaves raised with no character behind it.
    (void)ns::rd(regs, ns::REG_RBR);
#endif
    ns::wr(regs, ns::REG_MCR, ns::MCR_DTR | ns::MCR_RTS);
    // An overrun latched before the reset above, and a character framed across the divisor
    // change: its tag would leave on a bare read and the character be delivered as good.
    bool dropped = false;
    (void)line_status(&found, &dropped);

    u->regs = regs;
    u->window = static_cast<uint16_t>(window);
    u->engine_word = static_cast<uint16_t>(divisor);
    u->stats = cfg->stats;
    kos_uart_stats_measure(u->stats, KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_DROPPED
                                         | KOS_UART_STAT_RX_FRAMING | KOS_UART_STAT_RX_PARITY);
    ns::wr(u->regs, ns::REG_IER, ns::IER_ERBFI | ns::IER_ELSI);
    return rate;
}

int32_t read(struct kos_uart* u, unsigned char* dst, uint32_t n)
{
    uint32_t got = 0;
    bool empty = false;
    for (uint32_t seen = 0; seen < n; seen++)
    {
        bool dropped = false;
        uint32_t const lsr = line_status(u, &dropped);
        if (dropped)
        {
            continue;
        }
        if ((lsr & ns::LSR_DR) == 0u)
        {
            empty = true;
            break;
        }
        dst[got] = static_cast<unsigned char>(ns::rd(u->regs, ns::REG_RBR));
        got++;
    }
    kos_counter_increment(&u->stats->rx_bytes, got);
    return kickos::driver::front::read_count(got, empty);
}

int32_t write(struct kos_uart* u, unsigned char const* src, uint32_t n)
{
    uint32_t i = 0;
    bool dropped = false;
    // THRE is the transmit FIFO empty, the only occupancy the part reports (8.4.1). Arming on a
    // FIFO that emptied since this read still raises: THRE is the cause while ETBEI is set
    // (8.6.3 bit 5, 8.6.6), and its other reset is the IIR read nothing here makes (Table 5).
    if ((line_status(u, &dropped) & ns::LSR_THRE) != 0u)
    {
        while (i < n and i < ns::TX_FIFO_DEPTH)
        {
            ns::wr(u->regs, ns::REG_THR, src[i]);
            i++;
        }
    }
    tx_int_set(u->regs, i < n);
    return static_cast<int32_t>(i);
}

// Drained is the strong form here: TEMT is the FIFO and the shift register both empty (8.6.3).
int32_t drained(struct kos_uart* u)
{
    bool dropped = false;
    if ((line_status(u, &dropped) & ns::LSR_TEMT) != 0u)
    {
        return 0;
    }
    return -KOS_EBUSY;
}

// Each sleep lasts a character at least, so the FIFO and the shifter have emptied by the last one
// unless the baud generator is stopped.
int32_t flush(struct kos_uart* u)
{
    return kickos::driver::front::uart_flush_timed(
        u, kickos::driver::front::uart_char_time(16ull * u->engine_word, ns::CLOCK_HZ),
        ns::TX_FIFO_DEPTH + 1u);
}

// A 16550 has no transmit or receive enable: this only silences its interrupts.
int32_t close(struct kos_uart* u)
{
    ns::wr(u->regs, ns::REG_IER, 0);
    return 0;
}

}
