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

extern "C" int mortal_reply_recv(kos_reply_t client, void* buf, size_t reply_len, size_t recv_cap, struct kos_recv* r)
{
    int const rc = kos_reply_recv(client, buf, reply_len, recv_cap, r);
    if (r->len != 0u and static_cast<unsigned char const*>(buf)[r->len - 1u] == END)
    {
        // Not every build resets a program's globals at a restart.
        g_stopped = false;
        kos_thread_exit(1);
    }
    return rc;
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
