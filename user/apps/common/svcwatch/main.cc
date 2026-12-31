// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A client of a server a program writes: it asks for an event, waits for it on the bit its `watches` gives
// the server's path, and finds it told, twice.

#include <kickos/apps/given.h>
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
        int32_t const n = kos_call(kickos::apps::endpoint("/svc/note"), &msg, sizeof(msg), sizeof(msg), KOS_NEVER);
        if (n < 0)
        {
            return n;
        }
        return static_cast<int32_t>(msg);
    }
}

int main(int, char**)
{
    struct kos_event const events = kickos::apps::event("/self/events");
    for (int32_t i = 0; i < 2; i++)
    {
        int rc = ask(1u);
        arm("event asked for", rc == i, rc);
        uint32_t bits = 0u;
        rc = kos_event_wait(events, kos::after(std::chrono::seconds{5}), &bits);
        arm("told on the path's own bit", rc == 0 and bits == EVENT, static_cast<int>(bits));
        rc = ask(0u);
        arm("the event is there", rc == i + 1, rc);
    }
    kos_cap_t watcher = KOS_CAP_NONE;
    int const none = kos_find_watcher(0u, &watcher, nullptr);
    arm("nobody watches the client", none == -KOS_ENOENT, none);
    char m[64];
    ksnprintf(m, sizeof(m), "[svcwatch] PASS (%d arms)\n", g_arms);
    kos::print(m);
    return 0;
}
