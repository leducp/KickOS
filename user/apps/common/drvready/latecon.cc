// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// latecon <the UART> <the path it serves>: a console driver, polled, that is slow to start. Its first
// instance gives up on its device and ends before its first receive. The next one serves, long after the
// init started it.

#include <kickos/apps/given.h>
#include <kickos/driver/uart.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/uart.h>

#include "starts.h"

#include <chrono>

#include <stdint.h>
#include <string.h>

namespace
{
    constexpr std::chrono::milliseconds BUDGET{100};
    constexpr std::chrono::milliseconds LATE{500};

    void put(struct kos_uart* uart, char const* bytes, size_t n)
    {
        size_t done = 0u;
        while (done < n)
        {
            int32_t const took = kos_uart_write(uart, reinterpret_cast<unsigned char const*>(bytes) + done,
                                                static_cast<uint32_t>(n - done));
            if (took > 0)
            {
                done += static_cast<size_t>(took);
            }
            else if (took != -KOS_EAGAIN)
            {
                return;
            }
        }
    }

    void say(struct kos_uart* uart, char const* line)
    {
        put(uart, line, strlen(line));
        (void)kos_uart_flush(uart, KOS_NEVER);
    }
}

int main(int, char** argv)
{
    struct kos_uart_stats stats = {};
    struct kos_uart_config cfg = {}; // baud 0: the rate the kernel left
    cfg.stats = &stats;
    cfg.data_bits = 8;
    cfg.parity = KOS_UART_PARITY_NONE;
    cfg.stop_bits = 1;
    struct kos_uart uart = {};
    int32_t const opened = kos_uart_open(&uart, argv[1], &cfg);
    if (opened != 0)
    {
        return -opened;
    }
    auto const starts = kickos::apps::memory<drvready::Starts volatile>("/shm/starts");
    uint32_t const start = starts->count + 1u;
    starts->count = start;
    if (start == 1u)
    {
        say(&uart, "[latecon] never ready\r\n");
        kos::sleep_for(BUDGET);
        return KOS_ETIMEDOUT;
    }
    kos::sleep_for(LATE);
    say(&uart, "[latecon] ready late\r\n");

    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, kickos::apps::served(argv[2]), 0u, KOS_NEVER);
    char msg[KOS_EP_MSG_MAX];
    starts->ready = 1u;
    while (true)
    {
        int32_t const n = kos_reply_recv(KOS_REPLY_NONE, msg, kos_call_lens_pack(0u, sizeof(msg)), &opts);
        if (n < 0)
        {
            return -n;
        }
        bool const writer = kos_badge_grants(opts.info.badge, KOS_RIGHT_WRITE);
        if (opts.info.reply_to != KOS_REPLY_NONE)
        {
            struct kos_uart_rsp rsp = {};
            rsp.status = -KOS_ENOSYS;
            if (not writer)
            {
                rsp.status = -KOS_EACCES;
            }
            else if (static_cast<size_t>(n) >= sizeof(struct kos_uart_req) and msg[0] == KOS_UART_DRAIN)
            {
                rsp.status = kos_uart_flush(&uart, KOS_NEVER); // the deadline is its client's
            }
            (void)kos_reply(opts.info.reply_to, &rsp, sizeof(rsp));
        }
        else if (writer)
        {
            put(&uart, msg, static_cast<size_t>(n));
        }
    }
}
