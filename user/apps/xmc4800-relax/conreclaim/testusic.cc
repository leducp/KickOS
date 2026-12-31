// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// testusic <the UART> <the path it serves>: a console driver over an XMC4800 USIC channel, polled. A plain
// send is console bytes and KOS_UART_DRAIN drains them. A zero-length kos_call asks it to scramble the
// channel, answered 0 once the clock is gated, so nothing reaches the wire after it unless the kernel
// reclaims the console.

#include <kickos/apps/given.h>
#include <kickos/driver/uart.h>
#include <kickos/io/mmio.h> // r32
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/uart.h>

#include <regs/usic.h>

#include <stdint.h>
#include <string.h>

namespace ru = kickos::xmc::reg::usic;

namespace
{
    // A channel that never reports room costs one bounded delay, and the rest of the line is dropped.
    constexpr uint32_t TX_POLL_TIMEOUT = 1000000u;

    void put(struct kos_uart* dev, char const* bytes, size_t n)
    {
        for (size_t i = 0; i < n; i++)
        {
            unsigned char const byte = static_cast<unsigned char>(bytes[i]);
            uint32_t polls = 0u;
            while (kos_uart_write(dev, &byte, 1u) != 1)
            {
                polls++;
                if (polls == TX_POLL_TIMEOUT)
                {
                    return;
                }
            }
        }
    }

    void put_text(struct kos_uart* dev, char const* s)
    {
        put(dev, s, strlen(s));
    }

    // FDR, BRG and CCR are write-PV-only on this part and discard an unprivileged store, so only
    // the U,PV-writable registers are wrecked. The clock gate goes LAST: once it lands, every
    // later store to the channel is dropped.
    void scramble(uintptr_t regs)
    {
        r32(regs + ru::off::SCTR) = 0u;
        r32(regs + ru::off::TCSR) = 0u;
        r32(regs + ru::off::PCR) = 0u;
        r32(regs + ru::off::KSCFG) = ru::KSCFG_BPMODEN;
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
    struct kos_uart dev = {};
    int32_t const opened = kos_uart_open(&dev, argv[1], &cfg);
    if (opened != 0)
    {
        return -opened;
    }
    put_text(&dev, "[testusic] driver up (polled TX)\n");

    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, kickos::apps::served(argv[2]), 0u, KOS_NEVER);
    char msg[KOS_EP_MSG_MAX];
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
            else if (n == 0)
            {
                put_text(&dev, "[testusic] scrambling the channel, its clock gated last\n");
                (void)kos_uart_flush(&dev, KOS_NEVER);
                scramble(dev.regs);
                put_text(&dev, "[testusic] past the scramble (must NOT reach the wire)\n");
                rsp.status = 0;
            }
            else if (static_cast<size_t>(n) >= sizeof(struct kos_uart_req) and msg[0] == KOS_UART_DRAIN)
            {
                rsp.status = kos_uart_flush(&dev, KOS_NEVER); // the deadline is its client's
            }
            (void)kos_reply(opts.info.reply_to, &rsp, sizeof(rsp));
        }
        else if (writer)
        {
            put(&dev, msg, static_cast<size_t>(n));
        }
    }
}
