// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// condrv <the UART> <the path it serves> <lines>: a console driver, polled, which ends once it wrote <lines>
// lines. It serves no call, and answers each one so.

#include <kickos/apps/given.h>
#include <kickos/driver/uart.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace
{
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
                exit(-took);
            }
        }
    }
}

int main(int argc, char** argv)
{
    if (argc != 4)
    {
        return KOS_EINVAL;
    }
    kos::print("[condrv] a print of the console's own task (must NOT reach the wire)\n");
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
    char const UP[] = "[condrv] up\n";
    put(&uart, UP, strlen(UP));

    struct kos_recv r = {};
    r.until = KOS_NEVER;
    r.ep = kickos::apps::served(argv[2]);
    uint32_t lines = static_cast<uint32_t>(strtoul(argv[3], nullptr, 10));
    char msg[KOS_EP_MSG_MAX];
    while (lines != 0u)
    {
        int const rc = kos_recv(msg, sizeof(msg), &r);
        if (rc != 0)
        {
            return -rc;
        }
        if (r.reply_to != KOS_REPLY_NONE)
        {
            struct kos_uart_rsp rsp = {};
            rsp.status = -KOS_ENOSYS;
            (void)kos_reply(r.reply_to, &rsp, sizeof(rsp));
            continue;
        }
        put(&uart, msg, r.len);
        for (uint32_t i = 0u; i < r.len and lines != 0u; i++)
        {
            if (msg[i] == '\n')
            {
                lines--;
            }
        }
    }
    (void)kos_uart_flush(&uart, KOS_NEVER);
    return 0;
}
