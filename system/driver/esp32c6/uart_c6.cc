// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ESP32-C6 UART open, which turns the channel's bus and function clocks on. Everything below
// open is the family body in system/driver/espuart. Register facts: ESP32-C6 TRM v1.2 ch.27, via
// arch/riscv/chip/esp32c6/regs/uart.h.
//
// A write to a _SYNC register is inert until UART_REG_UPDATE carries it across (TRM section
// 27.5.1). CLKDIV_SYNC and CONF0_SYNC are both _SYNC; CONF1 is not.
//
// UART_REG_UPDATE clears once the UART core's clock domain has taken the values (TRM section
// 27.5.1), so one that stays set is a core that does not answer: -KOS_EIO, never the busy
// transmit path of -KOS_EBUSY.

#include <kickos/driver/uart.h>

#include "../front/uart_engine.h"
#include "../front/uart_pins.h"

#include <kickos/io/mmio.h>    // r32
#include <kickos/poll_bound.h> // KICKOS_POLL_SPIN_MAX
#include <kickos/sys.h>        // kos_periph_clock_hz
#include <kickos/sys/errno.h>  // KOS_EBADF, KOS_ENOTSUP, KOS_EBUSY, KOS_EIO

#include "../espuart/uart_esp.h"

#include <stdint.h>

namespace
{
    namespace eu = kickos::espuart;
    namespace ru = eu::reg::uart;

    // Threshold 1: every byte raises. 32 leaves the transmitter a quarter of its 128-byte
    // FIFO to run on before the refill wake arrives.
    constexpr uint32_t RX_FULL_THRHD = 1;
    constexpr uint32_t TX_EMPTY_THRHD = 32;

    // Reading UART_REG_UPDATE back as 0 is what proves the LAST crossing finished (TRM
    // section 27.5.2.2), so it is waited for on both sides of a _SYNC burst.
    bool sync_idle(uintptr_t regs)
    {
        for (uint32_t i = 0; i < KICKOS_POLL_SPIN_MAX; i++)
        {
            if ((r32(regs + ru::OFF_REG_UPDATE) & ru::REG_UPDATE_BIT) == 0u)
            {
                return true;
            }
        }
        return false;
    }

    bool sync_commit(uintptr_t regs)
    {
        r32(regs + ru::OFF_REG_UPDATE) = ru::REG_UPDATE_BIT;
        return sync_idle(regs);
    }

    // CLKDIV_SYNC is a 12-bit integer plus a 4-bit 1/16 fraction and baud = fclk /
    // (int + frag/16) (TRM section 27.4.3.1), computed as fclk * 16 / clkdiv16 to stay in
    // integer arithmetic. Truncating, so the answer is the achieved rate rounded DOWN.
    int32_t achieved_baud(struct kos_uart const* u)
    {
        // PCR selects and divides the UART's source clock and is a kernel-reserved block, so the
        // holder of this window cannot read the select itself.
        uint32_t const clk = kos_periph_clock_hz(u->window);
        if (clk == 0u)
        {
            return -KOS_ENOTSUP;
        }
        uint32_t const clkdiv16 = eu::clkdiv16_of(r32(u->regs + ru::OFF_CLKDIV_SYNC));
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

    // Ahead of the rate too: kos_periph_clock_hz answers 0 for a gated function clock.
    int32_t const on = kickos::driver::front::uart_block_on(window);
    if (on != 0)
    {
        return on;
    }

    // Settled before the first write: a rate refused leaves the channel as found.
    uint32_t const clkdiv_found = r32(regs + ru::OFF_CLKDIV_SYNC);
    uint32_t const conf0_found = r32(regs + ru::OFF_CONF0_SYNC);
    // Only the four framing fields: the rest of CONF0_SYNC carries UART_MEM_CLK_EN, which
    // resets SET and gates the FIFO RAM clock.
    uint32_t const conf0 = (conf0_found & ~eu::CONF0_FRAME_MASK) | frame;
    uint32_t clkdiv16 = 0u;
    bool divisor_moves = false;
    if (cfg->baud != 0u)
    {
        uint32_t const clk = kos_periph_clock_hz(window);
        if (clk == 0u)
        {
            return -KOS_ENOTSUP;
        }
        // The nearest of the 12-bit integer and 4-bit fraction (TRM section 27.4.3.1). PCR's own
        // divider is reserved to the kernel.
        clkdiv16 = eu::clkdiv16_nearest(clk, cfg->baud);
        // The smallest divisor that keeps the channel at or under the part's top rate.
        uint64_t const top = ((static_cast<uint64_t>(clk) << 4) + ru::BAUD_MAX - 1u) / ru::BAUD_MAX;
        if (clkdiv16 == 0u or clkdiv16 < top)
        {
            return -KOS_ENOTSUP;
        }
        divisor_moves = eu::clkdiv16_of(clkdiv_found) != clkdiv16;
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

    // AN OPEN THAT MOVES NEITHER THE DIVISOR NOR THE FRAME WAITS FOR NOTHING AND CROSSES NOTHING:
    // a frame written under a byte still shifting truncates it.
    bool const moves = divisor_moves or conf0 != conf0_found;
    if (moves)
    {
        // The divisor and the frame move only on a drained transmitter: a byte still queued
        // would be re-timed or re-framed on the wire.
        if (not kickos::driver::front::uart_idle_spin(&found))
        {
            return -KOS_EBUSY;
        }
        if (not sync_idle(regs))
        {
            return -KOS_EIO;
        }
        // The crossing comes ahead of every other write, so its refusal has only the two staged
        // words to put back. UART_REG_UPDATE stays set: the TRM names no way to withdraw it, and
        // a crossing that completes late carries the words the channel already runs on.
        if (divisor_moves)
        {
            r32(regs + ru::OFF_CLKDIV_SYNC) = eu::clkdiv16_word(clkdiv16);
        }
        r32(regs + ru::OFF_CONF0_SYNC) = conf0;
        if (not sync_commit(regs))
        {
            r32(regs + ru::OFF_CLKDIV_SYNC) = clkdiv_found;
            r32(regs + ru::OFF_CONF0_SYNC) = conf0_found;
            return -KOS_EIO;
        }
    }

    r32(regs + ru::OFF_INT_ENA) = 0;

    // Read-modify-write: the rest of CONF1 carries the pad-inversion and flow-control bits
    // the ROM left.
    uint32_t conf1 = r32(regs + ru::OFF_CONF1);
    conf1 &= ~(ru::RXFIFO_FULL_THRHD_MASK << ru::RXFIFO_FULL_THRHD_S);
    conf1 &= ~(ru::TXFIFO_EMPTY_THRHD_MASK << ru::TXFIFO_EMPTY_THRHD_S);
    conf1 |= (RX_FULL_THRHD & ru::RXFIFO_FULL_THRHD_MASK) << ru::RXFIFO_FULL_THRHD_S;
    conf1 |= (TX_EMPTY_THRHD & ru::TXFIFO_EMPTY_THRHD_MASK) << ru::TXFIFO_EMPTY_THRHD_S;
    r32(regs + ru::OFF_CONF1) = conf1;

    if (moves)
    {
        // Bytes received under the rate or the frame that was are not this open's.
        eu::rx_discard(regs);
    }
    // After the discard, so the RXFIFO_FULL latch of the bytes read out drops with the rest.
    r32(regs + ru::OFF_INT_CLR) = 0xFFFFFFFFu;

    // RX_INT_MASK is armed only BELOW this, so a refusal here returns with INT_ENA 0.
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
