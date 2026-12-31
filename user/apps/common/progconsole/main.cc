// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The two clients of a UART the uart program serves: progconsole <the path> <the one right it holds>. Each
// is refused what the other may do, and told of nothing the other may know: `read` of bytes received,
// `write` of room after a short write. The writer waits for the reader's end, so a bit raised for a byte
// received would be there by then. A UART that takes a whole write at once never cuts one short.

#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>

#include <chrono>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace
{
    constexpr uint32_t CONSOLE_EVENT = 1u << 0;
    constexpr uint32_t READER_ENDED = 1u << 1;
    constexpr std::chrono::seconds WAIT{20};
    constexpr uint8_t TYPED = 'K'; // what the gate types, or a loopback UART brings back
    constexpr uint16_t LONG = 200u;
    constexpr int WRITES = 8; // more than the server queues

    char const* g_role = "";
    kos_cap_t g_events = KOS_CAP_NONE;

    void arm(char const* what, bool ok, int got)
    {
        char m[96];
        if (not ok)
        {
            ksnprintf(m, sizeof(m), "[progconsole] ERROR: %s: %s (%d)\n", g_role, what, got);
            kos::print(m);
            exit(1);
        }
        ksnprintf(m, sizeof(m), "[progconsole] ok - %s: %s\n", g_role, what);
        kos::print(m);
    }

    void read_only(kos_cap_t console)
    {
        uint8_t byte = 0u;
        int rc = kos_uart_call(console, KOS_UART_WRITE, 0u, 1u, &TYPED, nullptr, 0u);
        arm("a write refused", rc == -KOS_EACCES, rc);
        rc = kos_uart_call(console, KOS_UART_READ, 0u, 1u, nullptr, &byte, 1u);
        arm("a read taken", rc == 0, rc);
        // Told of room, it would find nothing to read.
        rc = kos_notify_wait(g_events, CONSOLE_EVENT, kos::after(WAIT), nullptr);
        arm("told", rc == 0, rc);
        rc = kos_uart_call(console, KOS_UART_READ, 0u, 1u, nullptr, &byte, 1u);
        arm("of a byte received", rc == 1 and byte == TYPED, rc);
    }

    void write_only(kos_cap_t console)
    {
        uint8_t bytes[LONG];
        memset(bytes, TYPED, sizeof(bytes));
        int rc = kos_uart_call(console, KOS_UART_READ, 0u, 1u, nullptr, bytes, 1u);
        arm("a read refused", rc == -KOS_EACCES, rc);
        bool cut = false;
        for (int i = 0; i < WRITES and not cut; i++)
        {
            rc = kos_uart_call(console, KOS_UART_WRITE, 0u, LONG, bytes, nullptr, 0u);
            cut = rc < static_cast<int>(LONG);
        }
        kos::print("\n");
        arm("written", rc >= 0, rc);
        if (cut)
        {
            rc = kos_notify_wait(g_events, CONSOLE_EVENT, kos::after(WAIT), nullptr);
            arm("a long write cut short, then told of room", rc == 0, rc);
        }
        kos::print("[progconsole] type now\n");
        uint32_t bits = 0u;
        rc = kos_notify_wait(g_events, CONSOLE_EVENT | READER_ENDED, kos::after(WAIT), &bits);
        arm("told of no byte received", rc == 0 and bits == READER_ENDED, static_cast<int>(bits));
        // A loopback UART shares the wire, and what it still sends could land in the last line.
        rc = kos_uart_call(console, KOS_UART_DRAIN, 0u, 0u, nullptr, nullptr, 0u);
        arm("drained", rc == 0, rc);
        kos::print("[progconsole] PASS\n");
    }
}

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        exit(1);
    }
    g_role = argv[2];
    g_events = kos_grant_notify("/self/events");
    kos_cap_t const console = kos_grant_endpoint(argv[1]);
    if (strcmp(g_role, "read") == 0)
    {
        read_only(console);
    }
    else
    {
        write_only(console);
    }
    return 0;
}
