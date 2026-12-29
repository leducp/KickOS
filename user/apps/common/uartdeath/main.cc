// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The client of a console program that dies with its queue full. The kernel takes the console back, the init
// starts the program again, and what is printed then comes out. What was queued is lost. Its verdict is its
// exit status too, for a console that never comes back.

#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>
#include <kickos/sys/cap_index.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>

#include <chrono>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace
{
    constexpr uint32_t CONSOLE_EVENT = 1u << 0;
    constexpr std::chrono::seconds LONGEST{10};
    constexpr char STOP[] = "\x13"; // mortal.cc
    constexpr char END[] = "\x18";
    constexpr uint16_t CHUNK = 200u;
    constexpr int WRITES = 8; // more than the program queues

    int g_step = 0;

    void need(char const* what, bool ok, int got)
    {
        g_step++;
        if (not ok)
        {
            char m[96];
            ksnprintf(m, sizeof(m), "[uartdeath] FAIL %s (%d)\n", what, got);
            kos::print(m);
            exit(g_step);
        }
    }
}

int main(int, char**)
{
    int rc = kos_notify_bind(kos_grant_notify("/init/events"));
    need("bind", rc == 0, rc);
    kos::print("[uartdeath] served by the first\n");
    rc = kos_console_flush(kos::after(LONGEST));
    need("the first drained", rc == 0, rc);

    kos::print(STOP);
    uint8_t lost[CHUNK];
    memset(lost, 'q', sizeof(lost));
    rc = CHUNK;
    for (int i = 0; i < WRITES and rc == CHUNK; i++)
    {
        rc = kos_uart_call(KOS_CAP_STDOUT, KOS_UART_WRITE, 0u, CHUNK, lost, nullptr, 0u);
    }
    need("its queue full", rc >= 0 and rc < CHUNK, rc);
    kos::print(END);

    struct kos_task_status st = {};
    rc = 0;
    while (rc == 0 and st.deaths == 0u)
    {
        rc = kos_notify_wait(CONSOLE_EVENT, kos::after(LONGEST), nullptr);
        (void)kos_task_status(0, &st);
    }
    need("told of its end", rc == 0 and st.deaths == 1u, rc);
    kos::print("[uartdeath] served by the second\n");
    rc = kos_console_flush(kos::after(LONGEST));
    need("the second drained", rc == 0, rc);
    (void)kos_task_status(0, &st);
    need("one restart", st.deaths == 1u and st.alive, static_cast<int>(st.deaths));
    kos::print("[uartdeath] PASS\n");
    return 0;
}
