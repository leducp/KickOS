// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// loopuart <path>: serves a UART with no hardware. What is sent comes back, LOAD bytes each millisecond as
// a transmit interrupt would pace it. A byte that finds the receive queue full waits on the wire. A zero
// byte is sent and never comes back, and the byte END ends the program.

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/byte_ring.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/uart.h>

#include <stdint.h>
#include <string.h>

namespace
{
    constexpr int32_t RATE = 115200;
    constexpr uint32_t LOAD = 32u;
    constexpr uint8_t END = 0x18u;
    constexpr uint32_t TX_SIZE = 512u;
    constexpr uint32_t RX_SIZE = 256u;

    struct kos_byte_ring g_tx = {};
    struct kos_byte_ring g_rx = {};
    unsigned char g_tx_bytes[TX_SIZE];
    unsigned char g_rx_bytes[RX_SIZE];
    bool g_tx_short = false;

    void tell(uint32_t right)
    {
        uint32_t badge = KOS_BADGE_NONE;
        uint32_t i = 0u;
        for (kos_cap_t cap = kos_grant_watcher(i, &badge); cap != KOS_CAP_NONE; cap = kos_grant_watcher(i, &badge))
        {
            if (kos_badge_grants(badge, right))
            {
                (void)kos_notify(cap);
            }
            i++;
        }
    }

    // Returns false for END.
    bool load()
    {
        bool received = false;
        uint8_t b = 0u;
        for (uint32_t i = 0u; i < LOAD and kos_byte_ring_peek(&g_tx, &b, 1u) == 1u; i++)
        {
            if (b == END)
            {
                return false;
            }
            if (b != 0u)
            {
                if (kos_byte_ring_push(&g_rx, &b, 1u) == 0u)
                {
                    break;
                }
                received = true;
            }
            kos_byte_ring_drop(&g_tx, 1u);
        }
        if (received)
        {
            tell(KOS_RIGHT_READ);
        }
        if (g_tx_short and kos_byte_ring_used(&g_tx) <= TX_SIZE / 2u)
        {
            g_tx_short = false;
            tell(KOS_RIGHT_WRITE);
        }
        return true;
    }

    // Answers the request in `msg` in place. Returns the reply's length.
    size_t serve(unsigned char* msg, size_t n)
    {
        struct kos_uart_req req = {};
        struct kos_uart_rsp rsp = {};
        size_t payload = 0u;
        if (n >= sizeof(req))
        {
            memcpy(&req, msg, sizeof(req));
        }
        switch (req.op)
        {
            case KOS_UART_CONFIGURE:
            {
                payload = sizeof(RATE);
                memcpy(msg + sizeof(rsp), &RATE, payload);
                rsp.len = sizeof(RATE);
                break;
            }
            case KOS_UART_WRITE:
            {
                rsp.len = static_cast<uint16_t>(kos_byte_ring_push(&g_tx, msg + sizeof(req), req.len));
                g_tx_short = g_tx_short or rsp.len < req.len;
                break;
            }
            case KOS_UART_READ:
            {
                uint32_t want = KOS_EP_MSG_MAX - sizeof(rsp);
                if (req.len < want)
                {
                    want = req.len;
                }
                payload = kos_byte_ring_pop(&g_rx, msg + sizeof(rsp), want);
                rsp.len = static_cast<uint16_t>(payload);
                break;
            }
            default:
            {
                rsp.status = -KOS_EINVAL;
                break;
            }
        }
        memcpy(msg, &rsp, sizeof(rsp));
        return sizeof(rsp) + payload;
    }
}

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return KOS_EINVAL;
    }
    kos_byte_ring_init(&g_tx, g_tx_bytes, TX_SIZE);
    kos_byte_ring_init(&g_rx, g_rx_bytes, RX_SIZE);
    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, kos_grant_endpoint(argv[1]), 0u, KOS_NEVER);
    unsigned char msg[KOS_EP_MSG_MAX];
    kos_reply_t client = KOS_REPLY_NONE;
    size_t answer = 0u;
    kos_monotonic_t next = kos_monotonic_now();
    while (true)
    {
        opts.until = KOS_NEVER;
        if (kos_byte_ring_used(&g_tx) != 0u)
        {
            opts.until = next;
        }
        int32_t const n = kos_reply_recv(client, msg, kos_call_lens_pack(answer, sizeof(msg)), &opts);
        client = KOS_REPLY_NONE;
        answer = 0u;
        if (n >= 0 and opts.info.reply_to != KOS_REPLY_NONE)
        {
            client = opts.info.reply_to;
            answer = serve(msg, static_cast<size_t>(n));
        }
        else if (n < 0 and n != -KOS_ETIMEDOUT and not kos::serve_transaction_failed(n))
        {
            return -n;
        }
        if (kos_monotonic_now().ns >= next.ns)
        {
            if (not load())
            {
                return 1;
            }
            next = kos::after(std::chrono::milliseconds{1});
        }
    }
}
