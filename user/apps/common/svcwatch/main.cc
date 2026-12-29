// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A client of a server a program writes: it asks for an event, waits for it on the bit its `watches` gives
// the server's path, and finds it told, twice.

#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>

#include <stdint.h>
#include <stdlib.h>

namespace
{
    constexpr uint32_t EVENT = 1u << 1; // the second entry of `watches`
    int g_arms = 0;

    void arm(char const* what, bool ok, int got)
    {
        char m[96];
        if (not ok)
        {
            ksnprintf(m, sizeof(m), "[svcwatch] ERROR: %s (%d)\n", what, got);
            kos::print(m);
            exit(1);
        }
        g_arms++;
        ksnprintf(m, sizeof(m), "[svcwatch] ok - %s\n", what);
        kos::print(m);
    }

    // The events told so far, or a refusal.
    int32_t ask(uint32_t for_one)
    {
        uint32_t msg = for_one;
        int32_t const n = kos_call(kos_grant_endpoint("/svc/note"), &msg, sizeof(msg), sizeof(msg), KOS_NEVER);
        if (n < 0)
        {
            return n;
        }
        return static_cast<int32_t>(msg);
    }
}

int main(int, char**)
{
    int rc = kos_notify_bind(kos_grant_notify("/init/events"));
    arm("bind", rc == 0, rc);
    for (int32_t i = 0; i < 2; i++)
    {
        rc = ask(1u);
        arm("event asked for", rc == i, rc);
        uint32_t bits = 0u;
        rc = kos_notify_wait(0xFFFFFFFFu, kos::after(std::chrono::seconds{5}), &bits);
        arm("told on the path's own bit", rc == 0 and bits == EVENT, static_cast<int>(bits));
        rc = ask(0u);
        arm("the event is there", rc == i + 1, rc);
    }
    kos_cap_t const watcher = kos_grant_watcher(0u, nullptr);
    arm("nobody watches the client", watcher == KOS_CAP_NONE, static_cast<int>(watcher));
    char m[64];
    ksnprintf(m, sizeof(m), "[svcwatch] PASS (%d arms)\n", g_arms);
    kos::print(m);
    return 0;
}
