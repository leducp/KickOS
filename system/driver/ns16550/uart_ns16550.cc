// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The 16550 backend of <kickos/driver/uart.h>; see uart_ns16550.h.
//
// Nothing here reads IIR: that read drops a pending transmit-empty interrupt (Table 5), so one
// taken between its raise and its service would lose the wake.

#include <kickos/driver/uart.h>
#include <kickos/driver/window.h>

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

    // Start, 8 data, parity and 2 stop bits: the longest character the part frames.
    constexpr uint64_t CHAR_BITS_MAX = 12u;

    constexpr uint64_t NS_PER_SEC = 1000000000ull;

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
        else if (cfg->parity != KOS_UART_PARITY_NONE)
        {
            return false;
        }
        *out_lcr = lcr;
        return true;
    }

    uint32_t read_divisor(uintptr_t regs)
    {
        uint32_t const lcr = ns::rd(regs, ns::REG_LCR);
        ns::wr(regs, ns::REG_LCR, lcr | ns::LCR_DLAB);
        uint32_t const high = ns::rd(regs, ns::REG_DLM);
        uint32_t const divisor = (high << 8) | (ns::rd(regs, ns::REG_DLL) & 0xFFu);
        ns::wr(regs, ns::REG_LCR, lcr);
        return divisor & DIVISOR_MAX;
    }

    // Leaves LCR as `frame`, DLAB clear.
    void write_divisor_and_frame(uintptr_t regs, uint32_t divisor, uint32_t frame)
    {
        ns::wr(regs, ns::REG_LCR, frame | ns::LCR_DLAB);
        ns::wr(regs, ns::REG_DLL, divisor & 0xFFu);
        ns::wr(regs, ns::REG_DLM, divisor >> 8);
        ns::wr(regs, ns::REG_LCR, frame);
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

    // One character at the divisor in place, rounded up. Reads it through DLAB, which only
    // moves the address decode (8.6.2): the transmitter shifts on.
    kos_duration_t char_time(uintptr_t regs)
    {
        uint64_t const clocks = CHAR_BITS_MAX * 16u * read_divisor(regs);
        uint64_t const nanoseconds = (clocks * NS_PER_SEC + ns::CLOCK_HZ - 1u) / ns::CLOCK_HZ;
        return kos_ns(static_cast<int64_t>(nanoseconds));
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
        if (nearest > DIVISOR_MAX)
        {
            return -KOS_ENOTSUP;
        }
        divisor = static_cast<uint32_t>(nearest);
    }
    else
    {
        divisor = read_divisor(regs);
    }
    // Ahead of the wait: a stopped baud generator never drains its transmitter.
    int32_t const rate = rate_of(clk, divisor);
    if (rate < 0)
    {
        return rate;
    }

    // What the open reads off LSR belongs to whoever ran before: counted nowhere.
    struct kos_uart_stats before = {};
    struct kos_uart found = {regs, static_cast<uint16_t>(window), &before};
    if (kos_uart_flush(&found) != 0)
    {
        return -KOS_EBUSY;
    }

    // No source is armed until the channel below is configured.
    ns::wr(regs, ns::REG_IER, 0);
    write_divisor_and_frame(regs, divisor, frame);
    ns::wr(regs, ns::REG_FCR, ns::FCR_ENABLE | ns::FCR_RX_RESET | ns::FCR_TX_RESET);
    ns::wr(regs, ns::REG_MCR, ns::MCR_DTR | ns::MCR_RTS);
    // An overrun latched before the reset above, and a character framed across the divisor
    // change: its tag would leave on a bare read and the character be delivered as good.
    bool dropped = false;
    (void)line_status(&found, &dropped);

    u->regs = regs;
    u->window = static_cast<uint16_t>(window);
    u->stats = cfg->stats;
    ns::wr(u->regs, ns::REG_IER, ns::IER_ERBFI | ns::IER_ELSI);
    return rate;
}

uint32_t kos_uart_read(struct kos_uart* u, unsigned char* dst, uint32_t n)
{
    uint32_t got = 0;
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
            break;
        }
        dst[got] = static_cast<unsigned char>(ns::rd(u->regs, ns::REG_RBR));
        got++;
    }
    kos_counter_increment(&u->stats->rx_bytes, got);
    return got;
}

uint32_t kos_uart_write(struct kos_uart* u, unsigned char const* src, uint32_t n)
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
    return i;
}

// Drained is the strong form here: TEMT is the FIFO and the shift register both empty (8.6.3).
int32_t kos_uart_drained(struct kos_uart* u)
{
    bool dropped = false;
    if ((line_status(u, &dropped) & ns::LSR_TEMT) != 0u)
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
    kos_duration_t const step = char_time(u->regs);
    // Each sleep lasts a character at least, so the FIFO and the shifter have emptied by the
    // last one unless the baud generator is stopped.
    for (uint32_t i = 0; i <= ns::TX_FIFO_DEPTH; i++)
    {
        kos_sleep_for(step);
        if (kos_uart_drained(u) == 0)
        {
            return 0;
        }
    }
    return -KOS_EBUSY;
}

// A 16550 has no transmit or receive enable: this only silences its interrupts.
int32_t kos_uart_close(struct kos_uart* u)
{
    if (u->regs == 0u)
    {
        return 0;
    }
    ns::wr(u->regs, ns::REG_IER, 0);
    u->regs = 0;
    return 0;
}

}
