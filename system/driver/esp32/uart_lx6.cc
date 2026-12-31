// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ESP32 (Xtensa LX6) UART open, which turns the channel's clock on and releases its reset.
// Everything below open is the family body in system/driver/espuart. Register facts: ESP32 TRM v5.8
// ch.19, via arch/xtensa/chip/esp32/regs/uart.h.

#include <kickos/driver/uart.h>

#include "../front/uart_engine.h"
#include "../front/uart_pins.h"

#include <kickos/io/mmio.h>   // r32
#include <kickos/sys.h>       // kos_periph_clock_hz
#include <kickos/sys/errno.h> // KOS_EBADF, KOS_ENOTSUP, KOS_EBUSY

#include "../espuart/uart_esp.h"

#include <stdint.h>

namespace
{
    namespace eu = kickos::espuart;
    namespace ru = eu::reg::uart;

    // CLKDIV is a 20-bit integer plus a 4-bit fraction (TRM Register 19.6), taken as sixteenths
    // (see regs/uart.h): baud = fclk / (int + frac/16), computed as fclk * 16 / clkdiv16 to stay
    // in integer arithmetic. Truncating, so the answer is the achieved rate rounded DOWN.
    int32_t achieved_baud(struct kos_uart const* u)
    {
        // CLKDIV counts the APB clock only while CONF0.TICK_REF_ALWAYS_ON selects it; with
        // that bit clear the same divisor is counted against REF_TICK.
        if ((r32(u->regs + ru::OFF_CONF0) & ru::CONF0_TICK_REF_ALWAYS_ON) == 0u)
        {
            return -KOS_ENOTSUP;
        }
        // APB is a function of a clock-source select the bootloader can have changed (TRM
        // v5.8 Table 7.2-4 p.169), and RTC_CNTL is a reserved block this window's holder
        // cannot read, so the rate comes from the kernel at runtime.
        uint32_t const clk = kos_periph_clock_hz(u->window);
        if (clk == 0u)
        {
            return -KOS_ENOTSUP;
        }
        uint32_t const clkdiv16 = eu::clkdiv16_of(r32(u->regs + ru::OFF_CLKDIV));
        if (clkdiv16 == 0u)
        {
            return -KOS_ENOTSUP; // a zero divisor stops the generator
        }
        uint64_t const rate = (static_cast<uint64_t>(clk) << 4) / clkdiv16;
        if (rate == 0u)
        {
            return -KOS_ENOTSUP;
        }
        return static_cast<int32_t>(rate);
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
    if (not eu::encode_frame(cfg, &frame))
    {
        return -KOS_ENOTSUP;
    }

    // Settled before the first write: a rate refused leaves the channel as found.
    uint32_t clkdiv16 = 0u;
    if (cfg->baud != 0u)
    {
        uint32_t const clk = kos_periph_clock_hz(window);
        if (clk == 0u)
        {
            return -KOS_ENOTSUP;
        }
        // The nearest of the 20-bit integer and 4-bit fraction (TRM Register 19.6).
        clkdiv16 = eu::clkdiv16_nearest(clk, cfg->baud);
        if (clkdiv16 == 0u)
        {
            return -KOS_ENOTSUP;
        }
    }

    int32_t const on = kickos::driver::front::uart_block_on(window);
    if (on != 0)
    {
        return on;
    }

    uint32_t const conf0_found = r32(regs + ru::OFF_CONF0);
    uint32_t conf0 = (conf0_found & ~eu::CONF0_FRAME_MASK) | frame;
    bool divisor_moves = false;
    if (cfg->baud != 0u)
    {
        divisor_moves = eu::clkdiv16_of(r32(regs + ru::OFF_CLKDIV)) != clkdiv16;
        // A programmed divisor was computed against APB, the one clock the kernel reports, so
        // the open selects it; an adopted divisor keeps the select it was found with.
        conf0 |= ru::CONF0_TICK_REF_ALWAYS_ON;
    }
    else
    {
        int32_t const adopted = achieved_baud(&found);
        if (adopted < 0)
        {
            return adopted;
        }
    }

    int32_t const routed = kickos::driver::front::uart_pins_route(device);
    if (routed != 0)
    {
        return routed;
    }

    // AN OPEN THAT MOVES NEITHER THE DIVISOR NOR CONF0 WAITS FOR NOTHING AND WRITES NEITHER: a
    // CONF0 store truncates a frame still shifting, and the kernel on another core may print
    // between the wait and the store.
    bool const moves = divisor_moves or conf0 != conf0_found;
    if (moves)
    {
        // The divisor and the frame move only on a drained transmitter: a byte still queued or
        // shifting would be re-timed or re-framed on the wire. Polled: the open has no source
        // armed yet.
        if (not kickos::driver::front::uart_idle_spin(&found))
        {
            return -KOS_EBUSY;
        }
    }

    r32(regs + ru::OFF_INT_ENA) = 0;
    r32(regs + ru::OFF_CONF1) =
        ((ru::TXFIFO_EMPTY_THRHD & ru::TXFIFO_EMPTY_THRHD_MASK) << ru::TXFIFO_EMPTY_THRHD_S)
        | ((ru::RXFIFO_FULL_THRHD & ru::RXFIFO_FULL_THRHD_MASK) << ru::RXFIFO_FULL_THRHD_S);

    if (moves)
    {
        if (divisor_moves)
        {
            r32(regs + ru::OFF_CLKDIV) = eu::clkdiv16_word(clkdiv16);
        }
        // Only the framing fields and the clock select: the rest of CONF0 carries the inversion,
        // flow-control and FIFO-reset bits.
        r32(regs + ru::OFF_CONF0) = conf0;
        // Bytes received under the rate or the frame that was are not this open's.
        eu::rx_discard(regs);
    }
    // After the discard: the RXFIFO_FULL clear is refused while the FIFO holds the threshold
    // (TRM Register 19.5), so the bytes an unmoved channel keeps raise at once.
    r32(regs + ru::OFF_INT_CLR) = 0xFFFFFFFFu;

    // RX_INT_MASK is armed only BELOW this, so a refusal returns with INT_ENA 0.
    int32_t const rate = achieved_baud(&found);
    if (rate < 0)
    {
        return rate;
    }
    *u = found;
    kos_uart_stats_measure(u->stats, KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_DROPPED
                                         | KOS_UART_STAT_RX_FRAMING | KOS_UART_STAT_RX_PARITY);
    r32(regs + ru::OFF_INT_ENA) = eu::RX_INT_MASK;
    return rate;
}

}
