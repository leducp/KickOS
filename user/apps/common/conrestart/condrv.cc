// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// condrv <the UART> <the path it serves> <lines>: a console driver, polled, which ends once it wrote <lines>
// lines.

#include <kickos/apps/given.h>
#include <kickos/driver/uart.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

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

    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, kickos::apps::served(argv[2]), KOS_RECV_NO_INFO, KOS_NEVER);
    uint32_t lines = static_cast<uint32_t>(strtoul(argv[3], nullptr, 10));
    char msg[KOS_EP_MSG_MAX];
    while (lines != 0u)
    {
        int32_t const n = kos_reply_recv(KOS_REPLY_NONE, msg, kos_call_lens_pack(0u, sizeof(msg)), &opts);
        if (n < 0)
        {
            return -n;
        }
        put(&uart, msg, static_cast<size_t>(n));
        for (int32_t i = 0; i < n and lines != 0u; i++)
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
