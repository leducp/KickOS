// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The connect of <kickos/driver/uart.h> and the calls of a UART another task serves, as messages of
// <kickos/sys/uart.h> to its endpoint, the `ep` of the handle.

#include <kickos/driver/uart_calls.h>

#include <kickos/sys.h>       // KOS_EP_MSG_MAX
#include <kickos/sys/bytes.h> // mem_copy
#include <kickos/sys/errno.h>
#include <kickos/sys/request.h>
#include <kickos/sys/uart.h>

#include <stdint.h>

namespace kickos::uart::proxy
{
namespace
{
    // What one message holds either way.
    constexpr uint32_t PIECE = KOS_EP_MSG_MAX - sizeof(struct kos_uart_req);
    static_assert(sizeof(struct kos_uart_req) >= KOS_ANSWER_DATA);

    // One message that asks for `ask` bytes, or carries them behind its header. Returns the bytes the service moved,
    // or the refusal, -KOS_EIO for an answer of more than was asked or of another length.
    int32_t move(kos_cap_t ep, unsigned char* msg, uint8_t op, uint32_t ask, kos_monotonic_t until)
    {
        if (until.ns <= KOS_POLL.ns)
        {
            until = KOS_NEVER; // a call always waits for its answer
        }
        struct kos_uart_req req = {};
        req.op = op;
        req.len = static_cast<uint16_t>(ask);
        mem_copy(msg, &req, sizeof(req));
        size_t len = sizeof(req);
        if (op == KOS_UART_WRITE)
        {
            len += ask;
        }
        size_t data = 0u;
        int32_t const moved = kos_request_call(ep, msg, len, KOS_EP_MSG_MAX, until, &data);
        if (moved < 0)
        {
            return moved;
        }
        if (static_cast<uint32_t>(moved) > ask or (op == KOS_UART_READ and data != static_cast<size_t>(moved)))
        {
            return -KOS_EIO;
        }
        return moved;
    }

    int32_t read(struct kos_uart* u, unsigned char* dst, uint32_t n, kos_monotonic_t until)
    {
        unsigned char msg[KOS_EP_MSG_MAX];
        int32_t const got = move(u->ep, msg, KOS_UART_READ, n, until);
        if (got == 0)
        {
            return -KOS_EAGAIN;
        }
        if (got > 0)
        {
            mem_copy(dst, msg + KOS_ANSWER_DATA, static_cast<size_t>(got));
            if (u->stats != nullptr)
            {
                kos_counter_increment(&u->stats->rx_bytes, static_cast<uint32_t>(got));
            }
        }
        return got;
    }

    int32_t write(struct kos_uart* u, unsigned char const* src, uint32_t n, kos_monotonic_t until)
    {
        if (n == 0u)
        {
            return 0;
        }
        unsigned char msg[KOS_EP_MSG_MAX];
        mem_copy(msg + sizeof(struct kos_uart_req), src, n);
        return move(u->ep, msg, KOS_UART_WRITE, n, until);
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
        .piece = PIECE,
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
