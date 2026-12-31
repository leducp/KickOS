// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The connect of <kickos/driver/uart.h> and the calls of a UART another task serves, as messages of
// <kickos/sys/uart.h> to its endpoint, the `ep` of the handle.

#include <kickos/driver/uart_calls.h>

#include <kickos/sys.h>       // KOS_EP_MSG_MAX
#include <kickos/sys/bytes.h> // mem_copy
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>

#include <stdint.h>

namespace kickos::uart::proxy
{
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
        if (u->stats != nullptr)
        {
            kos_counter_increment(&u->stats->rx_bytes, done);
        }
        if (got == 0 and n != 0u)
        {
            got = -KOS_EAGAIN;
        }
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

    int32_t flush(struct kos_uart* u, kos_monotonic_t until)
    {
        if (kos_monotonic_now().ns < until.ns)
        {
            return served_drain(u->ep, until);
        }
        // A call whose deadline has passed has no answer to give, so the test is the service's.
        uint8_t msg[KOS_EP_MSG_MAX];
        int32_t const rc = kos_uart_call_in_place(u->ep, msg, KOS_UART_DRAIN, KOS_UART_F_NONBLOCK, 0, 0);
        if (rc > 0)
        {
            return 0;
        }
        if (rc == -KOS_EAGAIN and until.ns > KOS_POLL.ns)
        {
            return -KOS_ETIMEDOUT;
        }
        return rc;
    }

    int32_t close(struct kos_uart*)
    {
        return 0;
    }

    constexpr struct kos_uart_calls SERVICE = {
        .read = read,
        .write = write,
        .flush = flush,
        .close = close,
    };
}
}

extern "C" int32_t kos_uart_connect(struct kos_uart* u, char const* path, struct kos_uart_config const* cfg,
                                    kos_monotonic_t until)
{
    if (u == nullptr or path == nullptr or cfg == nullptr)
    {
        return -KOS_EINVAL;
    }
    *u = {};
    int32_t const bad = kos_uart_cfg_check(cfg);
    if (bad != 0)
    {
        return bad;
    }
    kos_cap_t ep = KOS_CAP_NONE;
    int const found = kos_find_endpoint(path, &ep);
    if (found != 0)
    {
        return found;
    }
    int32_t rate = kos_uart_configure(ep, cfg->baud, cfg->data_bits, cfg->parity, cfg->stop_bits, until);
    while (rate == -KOS_EAGAIN and until.ns > KOS_POLL.ns)
    {
        kickos::uart::served_retry_wait(until);
        rate = kos_uart_configure(ep, cfg->baud, cfg->data_bits, cfg->parity, cfg->stop_bits, until);
    }
    if (rate == 0)
    {
        return -KOS_EIO;
    }
    if (rate < 0)
    {
        return rate;
    }
    u->ep = ep;
    u->baud = static_cast<uint32_t>(rate);
    (void)kos_find_event(path, &u->event); // all zero in a task that does not watch the path
    u->stats = cfg->stats;
    u->calls = &kickos::uart::proxy::SERVICE;
    if (u->stats != nullptr)
    {
        kos_uart_stats_measure(u->stats, KOS_UART_STAT_RX_BYTES);
    }
    return 0;
}
