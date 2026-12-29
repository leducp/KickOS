// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/sys.h>
#include <kickos/sys/cap_index.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>

namespace
{
    // How long a console with too many drains waiting is left alone before the next try.
    constexpr int64_t BUSY_STEP_MS = 2;
}

int32_t kos_console_flush(kos_monotonic_t until)
{
    while (true)
    {
        union
        {
            struct kos_uart_req req;
            struct kos_uart_rsp rsp;
        } msg = {};
        msg.req.op = KOS_UART_DRAIN;
        int32_t const n = kos_call(KOS_CAP_STDOUT, &msg, sizeof(msg.req), sizeof(msg.rsp), until);
        if (n < 0)
        {
            return n;
        }
        if (static_cast<size_t>(n) < sizeof(msg.rsp))
        {
            return -KOS_EIO;
        }
        if (msg.rsp.status != -KOS_EAGAIN)
        {
            return msg.rsp.status;
        }
        kos_sleep_for(kos_ms(BUSY_STEP_MS));
    }
}
