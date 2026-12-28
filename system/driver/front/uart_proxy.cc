// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include "uart_proxy.h"

#include <kickos/sys.h>       // KOS_EP_MSG_MAX
#include <kickos/sys/bytes.h> // mem_copy
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>

#include <stdint.h>

namespace
{
    constexpr uint32_t WRITE_MAX = KOS_EP_MSG_MAX - sizeof(struct kos_uart_req);
    constexpr uint32_t READ_MAX = KOS_EP_MSG_MAX - sizeof(struct kos_uart_rsp);

    // One message of `ask` bytes asked or carried. Returns the bytes the service moved, or the
    // refusal, -KOS_EIO for a reply that claims more than was asked.
    int32_t move(kos_cap_t ep, uint8_t* msg, uint8_t op, uint32_t ask, uint32_t carried)
    {
        int32_t const moved = kos_uart_call_in_place(ep, msg, op, 0, static_cast<uint16_t>(ask), carried);
        if (moved > static_cast<int32_t>(ask))
        {
            return -KOS_EIO;
        }
        return moved;
    }

    // What a call returns that moved `done` bytes before `refusal`.
    int32_t count_or(uint32_t done, int32_t refusal)
    {
        if (done == 0u)
        {
            return refusal;
        }
        return static_cast<int32_t>(done);
    }

    int32_t drain(kos_cap_t ep, uint8_t flags)
    {
        uint8_t msg[KOS_EP_MSG_MAX];
        int32_t const rc = kos_uart_call_in_place(ep, msg, KOS_UART_DRAIN, flags, 0, 0);
        if (rc > 0)
        {
            return 0;
        }
        return rc;
    }
}

namespace kickos::uart::proxy
{

int32_t open(struct kos_uart* u, kos_cap_t ep, struct kos_uart_config const* cfg)
{
    int32_t const rate = kos_uart_configure(ep, cfg->baud, cfg->data_bits, cfg->parity, cfg->stop_bits);
    if (rate == 0)
    {
        return -KOS_EIO;
    }
    if (rate < 0)
    {
        return rate;
    }
    u->ep = ep;
    u->stats = cfg->stats;
    kos_uart_stats_measure(u->stats, KOS_UART_STAT_RX_BYTES);
    return rate;
}

int32_t read(struct kos_uart* u, unsigned char* dst, uint32_t n)
{
    uint8_t msg[KOS_EP_MSG_MAX];
    uint32_t done = 0;
    int32_t got = 0;
    while (done < n)
    {
        uint32_t ask = n - done;
        if (ask > READ_MAX)
        {
            ask = READ_MAX;
        }
        got = move(u->ep, msg, KOS_UART_READ, ask, 0u);
        if (got <= 0)
        {
            break;
        }
        mem_copy(dst + done, msg + sizeof(struct kos_uart_rsp), static_cast<uint32_t>(got));
        done += static_cast<uint32_t>(got);
        if (static_cast<uint32_t>(got) < ask)
        {
            break;
        }
    }
    kos_counter_increment(&u->stats->rx_bytes, done);
    return count_or(done, got);
}

int32_t write(struct kos_uart* u, unsigned char const* src, uint32_t n)
{
    uint8_t msg[KOS_EP_MSG_MAX];
    uint32_t done = 0;
    int32_t took = 0;
    while (done < n)
    {
        uint32_t ask = n - done;
        if (ask > WRITE_MAX)
        {
            ask = WRITE_MAX;
        }
        mem_copy(msg + sizeof(struct kos_uart_req), src + done, ask);
        took = move(u->ep, msg, KOS_UART_WRITE, ask, ask);
        if (took <= 0)
        {
            break;
        }
        done += static_cast<uint32_t>(took);
        if (static_cast<uint32_t>(took) < ask)
        {
            break;
        }
    }
    return count_or(done, took);
}

int32_t flush(struct kos_uart* u)
{
    return drain(u->ep, 0);
}

int32_t drained(struct kos_uart* u)
{
    return drain(u->ep, KOS_UART_F_NONBLOCK);
}

}
