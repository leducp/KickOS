// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Two tasks that print, each to a log service of its own (`stdout:` in system.yaml), beside main, which prints
// to the system's standard output. Each log holds what its writer printed and nothing else. Then one of
// the two services ends for good: its writer is refused, and the other prints on. No line of a writer reaches
// the system's console, which the judge reads.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>

#include "ownout.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>

namespace
{
    constexpr std::chrono::seconds LONGEST{10};
    int g_arms = 0;

    void arm(char const* what, bool ok, int got)
    {
        char m[96];
        if (not ok)
        {
            ksnprintf(m, sizeof(m), "[ownout] ERROR: %s (%d)\n", what, got);
            kos::print(m);
            exit(1);
        }
        g_arms++;
        ksnprintf(m, sizeof(m), "[ownout] ok - %s\n", what);
        kos::print(m);
    }

    bool comes(uint32_t const* word)
    {
        kos_monotonic_t const until = kos::after(LONGEST);
        while (__atomic_load_n(word, __ATOMIC_ACQUIRE) == 0u)
        {
            if (kos_monotonic_now().ns > until.ns)
            {
                return false;
            }
            kos::sleep_for(std::chrono::milliseconds{2});
        }
        return true;
    }

    bool holds(char const* path, char const* expected)
    {
        char text[ownout::TEXT_MAX] = {ownout::TEXT};
        int32_t const n = kos_call(kickos::apps::endpoint(path), text, 1u, sizeof(text), KOS_NEVER);
        return n == static_cast<int32_t>(strlen(expected)) and memcmp(text, expected, strlen(expected)) == 0;
    }
}

int main(int, char**)
{
    auto const shared = kickos::apps::memory<ownout::Shared>("/shm/ownout");
    struct kos_event const events = kickos::apps::event("/self/events");
    ownout::Record const& one = shared->writer[0];
    ownout::Record const& two = shared->writer[1];

    arm("both writers wrote", comes(&one.wrote) and comes(&two.wrote), 0);
    arm("the first log holds the first writer's lines alone",
        holds("/svc/log0", "writer-0: printf\nwriter-0: cout\nwriter-x: kos_print\n"), 0);
    arm("the second log holds the second writer's lines alone",
        holds("/svc/log1", "writer-1: printf\nwriter-1: cout\nwriter-x: kos_print\n"), 0);
    arm("each drains its own", one.flushed == 0 and two.flushed == 0, one.flushed);

    char end[1] = {ownout::END};
    int rc = kos_call(kickos::apps::endpoint("/svc/log0"), end, 1u, 0u, KOS_NEVER);
    struct kos_task_status st = {};
    while (rc == 0 and st.deaths == 0u)
    {
        rc = kos_event_wait(events, kos::after(LONGEST), nullptr);
        (void)kos_task_status(0, &st);
    }
    // The init lets go of the endpoint of a task it will not start again before main, below it, runs.
    arm("the first log service is gone for good", rc == 0 and not st.alive, rc);

    __atomic_store_n(&shared->go, 1u, __ATOMIC_RELEASE);
    arm("both writers ended", comes(&one.ended) and comes(&two.ended), 0);
    arm("the first writer is refused", one.late == -1 and one.error == ECONNREFUSED, one.error);
    arm("the second writer writes on", two.late == 15 and two.error == 0, two.error);
    arm("in its own log",
        holds("/svc/log1", "writer-1: printf\nwriter-1: cout\nwriter-x: kos_print\nwriter-x: late\n"), 0);
    char m[64];
    ksnprintf(m, sizeof(m), "[ownout] PASS (%d arms)\n", g_arms);
    kos::print(m);
    return 0;
}
