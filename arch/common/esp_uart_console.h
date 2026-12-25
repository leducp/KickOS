// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The kernel console's edge on the ESP UART, for a part that aliases its register namespace into
// kickos::espuart (its regs/uart.h, included first): the console UART the board names, the
// ring's TX backend and the polled writer.

#ifndef KICKOS_ARCH_COMMON_ESP_UART_CONSOLE_H
#define KICKOS_ARCH_COMMON_ESP_UART_CONSOLE_H

#include <kickos/arch/console_poll.h>
#include <kickos/config/limits.h> // KICKOS_POLL_SPIN_MAX
#include <kickos/console_tx.h>
#include <kickos/io/mmio.h>

#include <stddef.h>
#include <stdint.h>

#include "board_pins.h"

namespace kickos::espuart::con
{
    constexpr uintptr_t BASE = KICKOS_BOARD_CONSOLE_BASE;
    constexpr uintptr_t FIFO = BASE + reg::uart::OFF_FIFO;
    constexpr uintptr_t INT_ST = BASE + reg::uart::OFF_INT_ST;
    constexpr uintptr_t INT_ENA = BASE + reg::uart::OFF_INT_ENA;
    constexpr uintptr_t INT_CLR = BASE + reg::uart::OFF_INT_CLR;
    constexpr uintptr_t CLKDIV = BASE + reg::uart::OFF_CLKDIV;
    constexpr uintptr_t STATUS = BASE + reg::uart::OFF_STATUS;
    constexpr uintptr_t CONF0 = BASE + reg::uart::OFF_CONF0;
    constexpr uintptr_t CONF1 = BASE + reg::uart::OFF_CONF1;
}

extern "C" void kickos_isr_irq(int line);

namespace kickos::espuart
{
    // The row of `uarts` whose block is at `base`, or null. A pointer, not a copy: a struct
    // returned by value is a memcpy call.
    template <typename Uart, size_t N>
    constexpr Uart const* uart_find(Uart const (&uarts)[N], uintptr_t base)
    {
        for (Uart const& u : uarts)
        {
            if (u.base == base)
            {
                return &u;
            }
        }
        return nullptr;
    }

    template <typename Route, size_t N>
    void lines_post(Route const (&routes)[N], uint32_t lines)
    {
        for (Route const& route : routes)
        {
            if ((lines & (1u << static_cast<unsigned>(route.line))) != 0u)
            {
                kickos_isr_irq(route.line);
            }
        }
    }
}

namespace kickos::espuart::console
{
    // Every source off and forgotten, and the TX-empty threshold set.
    inline void quiesce(uint32_t tx_empty_threshold)
    {
        r32(con::INT_ENA) = 0;
        r32(con::INT_CLR) = 0xFFFFFFFFu;
        r32(con::CONF1) = (r32(con::CONF1)
                           & ~(reg::uart::TXFIFO_EMPTY_THRHD_MASK << reg::uart::TXFIFO_EMPTY_THRHD_S))
                          | (tx_empty_threshold << reg::uart::TXFIFO_EMPTY_THRHD_S);
    }

    // STATUS.TXFIFO_CNT reaching 0 leaves up to one frame still clocking out of the shifter; an
    // idle ST_UTX_OUT means the transmitter is done.
    inline void flush_sync(void)
    {
        for (uint32_t spin = 0; spin <= KICKOS_POLL_SPIN_MAX; spin++)
        {
            uint32_t const queued = (r32(con::STATUS) >> reg::uart::TXFIFO_CNT_S)
                                    & reg::uart::TXFIFO_CNT_MASK;
            uint32_t const tx_fsm = (r32(con::BASE + reg::uart::OFF_TX_FSM) >> reg::uart::ST_UTX_OUT_S)
                                    & reg::uart::ST_UTX_OUT_MASK;
            if (queued == 0 and tx_fsm == reg::uart::ST_UTX_OUT_IDLE)
            {
                return;
            }
        }
    }

    inline int tx_slot_free(void)
    {
        uint32_t const queued = (r32(con::STATUS) >> reg::uart::TXFIFO_CNT_S)
                                & reg::uart::TXFIFO_CNT_MASK;
        if (queued < reg::uart::TXFIFO_LIMIT)
        {
            return 1;
        }
        return 0;
    }

    // The TX-empty source is a latch only INT_CLR drops, and the kernel drain runs with its line
    // unmasked: left standing once the FIFO passed the threshold, it re-enters the dispatcher for
    // as long as the ring holds bytes.
    inline void tx_push(uint8_t b)
    {
        r32(con::FIFO) = b;
        r32(con::INT_CLR) = reg::uart::TXFIFO_EMPTY_INT;
    }

    // The stale latch of a stopped burst is dropped first, or it raises the instant the source
    // is armed.
    inline void tx_irq_enable(void)
    {
        r32(con::INT_CLR) = reg::uart::TXFIFO_EMPTY_INT;
        r32(con::INT_ENA) = r32(con::INT_ENA) | reg::uart::TXFIFO_EMPTY_INT;
    }

    inline void tx_irq_disable(void)
    {
        r32(con::INT_ENA) = r32(con::INT_ENA) & ~reg::uart::TXFIFO_EMPTY_INT;
    }

    inline constexpr console_tx_backend backend = {tx_slot_free, tx_push, tx_irq_enable,
                                                   tx_irq_disable, &kickos_console_tx_storage};

    inline bool write_sync(char const* buf, size_t n)
    {
        return console_poll::write<tx_slot_free, tx_push>(buf, n);
    }
}

#endif
