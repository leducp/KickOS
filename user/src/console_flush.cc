// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/driver/uart_calls.h>
#include <kickos/sys.h>
#include <kickos/sys/cap_index.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>

namespace kickos::uart
{

void served_retry_wait(kos_monotonic_t until)
{
    constexpr int64_t STEP_MS = 2;
    kos_monotonic_t wake = kos_after(kos_monotonic_now(), kos_ms(STEP_MS));
    if (until.ns < wake.ns)
    {
        wake = until;
    }
    kos_sleep_until(wake);
}

int32_t served_drain(kos_cap_t ep, kos_monotonic_t until)
{
    while (true)
    {
        union
        {
            struct kos_uart_req req;
            struct kos_uart_rsp rsp;
        } msg = {};
        msg.req.op = KOS_UART_DRAIN;
        int32_t const n = kos_call(ep, &msg, sizeof(msg.req), sizeof(msg.rsp), until);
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
        served_retry_wait(until);
    }
}

}

int32_t kos_console_flush(kos_monotonic_t until)
{
    return kickos::uart::served_drain(KOS_CAP_STDOUT, until);
}
