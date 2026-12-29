// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A UART served by a program, and here the console: progconsole_server <the UART> <the path it serves>.
// One thread and one wait, for a request and for the UART's interrupt. It speaks <kickos/sys/uart.h>:
// the framed write, read and drain, and the plain send every standard output is.

#include <kickos/driver/uart.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/byte_ring.h>
#include <kickos/sys/console_ring.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/uart.h>

#include <chrono>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace
{
    constexpr uint32_t UART_EVENT = 1u << 0; // the UART is the first thing the task watches
    constexpr uint32_t QUEUE = 64u;
    constexpr uint32_t SEGMENT = 32u;
    constexpr std::chrono::milliseconds DRAIN{200};
    constexpr std::chrono::microseconds DRAIN_STEP{100};

    struct kos_uart g_uart = {};
    struct kos_uart_stats g_stats = {};
    struct kos_byte_ring g_tx;
    struct kos_byte_ring g_rx;
    unsigned char g_tx_bytes[QUEUE];
    unsigned char g_rx_bytes[QUEUE];
    bool g_tx_short = false;

    // Tells the clients that hold `right`.
    void tell(uint32_t right)
    {
        uint32_t badge = KOS_BADGE_NONE;
        kos_cap_t client = kos_grant_watcher(0u, &badge);
        for (uint32_t i = 1u; client != KOS_CAP_NONE; i++)
        {
            if (kos_badge_grants(badge, right))
            {
                (void)kos_notify(client);
            }
            client = kos_grant_watcher(i, &badge);
        }
    }

    void send_queued()
    {
        uint32_t have = 0u;
        uint32_t took = 0u;
        do
        {
            unsigned char seg[SEGMENT];
            have = kos_byte_ring_peek(&g_tx, seg, SEGMENT);
            // Called with nothing left too, which is what disarms the transmit interrupt.
            took = static_cast<uint32_t>(kos_uart_write(&g_uart, seg, have));
            kos_byte_ring_drop(&g_tx, took);
        } while (took == have and have == SEGMENT);
        if (g_tx_short and kos_byte_ring_used(&g_tx) <= QUEUE / 2u)
        {
            g_tx_short = false;
            tell(KOS_RIGHT_WRITE);
        }
    }

    void serve_interrupt()
    {
        unsigned char seg[SEGMENT];
        uint32_t const got = static_cast<uint32_t>(kos_uart_read(&g_uart, seg, SEGMENT));
        (void)kos_byte_ring_push(&g_rx, seg, got);
        send_queued();
        if (got != 0u)
        {
            tell(KOS_RIGHT_READ);
        }
    }

    // A console write: its sender waits in the endpoint's queue while this one waits for room.
    void send_all(unsigned char const* bytes, uint32_t n)
    {
        uint32_t done = 0u;
        while (true)
        {
            done += kos_byte_ring_push(&g_tx, bytes + done, n - done);
            send_queued();
            if (done == n)
            {
                return;
            }
            if (kos_byte_ring_space(&g_tx) == 0u and kos_notify_wait(UART_EVENT, KOS_NEVER, nullptr) == 0)
            {
                serve_interrupt();
            }
        }
    }

    int32_t drain()
    {
        kos_monotonic_t const until = kos::after(DRAIN);
        while (kos_byte_ring_used(&g_tx) != 0u or kos_uart_drained(&g_uart) != 0)
        {
            if (kos_monotonic_now().ns >= until.ns)
            {
                return -KOS_EBUSY;
            }
            // No interrupt says that the last byte left the shifter.
            if (kos_notify_wait(UART_EVENT, kos::after(DRAIN_STEP), nullptr) == 0)
            {
                serve_interrupt();
            }
        }
        return 0;
    }

    size_t reply(unsigned char* msg, int32_t status, uint32_t len, size_t payload)
    {
        struct kos_uart_rsp rsp = {};
        rsp.status = status;
        rsp.len = static_cast<uint16_t>(len);
        memcpy(msg, &rsp, sizeof(rsp));
        return sizeof(rsp) + payload;
    }

    // Answers the request in `msg` in place and returns the reply's length.
    size_t serve(uint32_t badge, unsigned char* msg, size_t n)
    {
        struct kos_uart_req req;
        if (n < sizeof(req))
        {
            return reply(msg, -KOS_EINVAL, 0u, 0u);
        }
        memcpy(&req, msg, sizeof(req));
        if (not kos_badge_grants(badge, kickos::console::op_right(req.op)))
        {
            return reply(msg, -KOS_EACCES, 0u, 0u);
        }
        switch (req.op)
        {
            case KOS_UART_WRITE:
            {
                if (req.len > n - sizeof(req))
                {
                    return reply(msg, -KOS_EINVAL, 0u, 0u);
                }
                uint32_t const took = kos_byte_ring_push(&g_tx, msg + sizeof(req), req.len);
                g_tx_short = g_tx_short or took < req.len;
                send_queued();
                return reply(msg, 0, took, 0u);
            }
            case KOS_UART_READ:
            {
                uint32_t want = req.len;
                if (want > QUEUE)
                {
                    want = QUEUE;
                }
                uint32_t const got = kos_byte_ring_pop(&g_rx, msg + sizeof(struct kos_uart_rsp), want);
                return reply(msg, 0, got, got);
            }
            case KOS_UART_DRAIN:
            {
                return reply(msg, drain(), 0u, 0u);
            }
            default:
            {
                return reply(msg, -KOS_EINVAL, 0u, 0u);
            }
        }
    }
}

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        exit(1);
    }
    kos_byte_ring_init(&g_tx, g_tx_bytes, QUEUE);
    kos_byte_ring_init(&g_rx, g_rx_bytes, QUEUE);
    struct kos_uart_config cfg = {};
    cfg.stats = &g_stats;
    cfg.baud = 115200u;
    cfg.data_bits = 8u;
    cfg.parity = KOS_UART_PARITY_NONE;
    cfg.stop_bits = 1u;
    if (kos_uart_open(&g_uart, argv[1], &cfg) <= 0 or kos_notify_bind(kos_grant_notify("/init/events")) != 0)
    {
        exit(1);
    }

    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, kos_grant_endpoint(argv[2]), 0u, KOS_NEVER);
    unsigned char msg[KOS_EP_MSG_MAX];
    kos_reply_t answered = KOS_REPLY_NONE;
    size_t answer = 0u;
    while (true)
    {
        opts.info.reply_to = KOS_REPLY_NONE;
        opts.info.badge = KOS_BADGE_NONE;
        opts.notify = UART_EVENT;
        int32_t const n = kos_reply_recv(answered, msg, kos_call_lens_pack(answer, sizeof(msg)), &opts);
        answered = KOS_REPLY_NONE;
        answer = 0u;
        // A request may come back with the interrupt.
        if (opts.notify != 0u)
        {
            serve_interrupt();
        }
        if (n == -KOS_ENOTIFY or n == -KOS_EFAULT)
        {
            continue;
        }
        if (n < 0)
        {
            exit(1);
        }
        if (opts.info.reply_to != KOS_REPLY_NONE)
        {
            answer = serve(opts.info.badge, msg, static_cast<size_t>(n));
            answered = opts.info.reply_to;
        }
        else if (kos_badge_grants(opts.info.badge, KOS_RIGHT_WRITE))
        {
            send_all(msg, static_cast<uint32_t>(n));
        }
    }
}
