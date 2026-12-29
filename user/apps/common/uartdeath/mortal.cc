// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the uart program calls in place of the two calls named here. A message that ends with END ends the
// program as it is received, and past a byte STOP its transmitter takes nothing more.

#include <kickos/driver/uart.h>
#include <kickos/kos.h>
#include <kickos/sys.h>

#include <stdint.h>

namespace
{
    constexpr unsigned char STOP = 0x13u;
    constexpr unsigned char END = 0x18u;

    bool g_stopped = false;
}

extern "C" int mortal_reply_recv(kos_reply_t client, void* buf, uintptr_t lens, struct kos_reply_recv_opts* opts)
{
    int const n = kos_reply_recv(client, buf, lens, opts);
    if (n > 0 and static_cast<unsigned char const*>(buf)[n - 1] == END)
    {
        // Not every build resets a program's globals at a restart.
        g_stopped = false;
        kos_exit(1);
    }
    return n;
}

extern "C" int32_t mortal_uart_write(struct kos_uart* u, unsigned char const* src, uint32_t n)
{
    for (uint32_t i = 0u; i < n and not g_stopped; i++)
    {
        if (src[i] == STOP)
        {
            g_stopped = true;
            return kos_uart_write(u, src, i);
        }
    }
    if (g_stopped)
    {
        return 0;
    }
    return kos_uart_write(u, src, n);
}
