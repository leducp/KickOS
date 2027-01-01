// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Two pairs of tasks that use each other (peer.cc). In the first the client is above its server in system.yaml, in the
// second below it. main, above them all, watches the two servers, and once they are gone for good compares what each
// call answered: the order of the file changes none of it. A last task is its own client.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "anyorder.h"

#include <stdint.h>
#include <stdlib.h>

namespace
{
    constexpr int32_t ANSWERED = sizeof(uint32_t);
    int g_arms = 0;

    void arm(char const* what, bool ok, int got)
    {
        char m[112];
        if (not ok)
        {
            ksnprintf(m, sizeof(m), "[anyorder] ERROR: %s (%d)\n", what, got);
            kos::print(m);
            exit(1);
        }
        g_arms++;
        ksnprintf(m, sizeof(m), "[anyorder] ok - %s\n", what);
        kos::print(m);
    }

    void client(char const* what, anyorder::Row const& row)
    {
        bool const same = row.calls == 4u and row.answer[0] == ANSWERED and row.answer[1] == -KOS_EPIPE
                          and row.answer[2] == ANSWERED and row.answer[3] == ANSWERED;
        arm(what, same, static_cast<int>(row.calls));
    }

    void server(char const* what, anyorder::Row const& row)
    {
        bool const same = row.calls == 5u and row.answer[0] == ANSWERED and row.answer[1] == ANSWERED
                          and row.answer[2] == ANSWERED and row.answer[3] == -KOS_ECONNREFUSED
                          and row.answer[4] == -KOS_ECONNREFUSED;
        arm(what, same, static_cast<int>(row.calls));
    }
}

int main(int, char**)
{
    struct kos_event const events = kickos::apps::event("/self/events");
    auto const shared = kickos::apps::memory<anyorder::Shared const>("/shm/anyorder");
    struct kos_task_status st[3] = {};
    int rc = 0;
    do
    {
        rc = kos_event_wait(events, KOS_NEVER, nullptr);
        (void)kos_task_status(0, &st[0]);
        (void)kos_task_status(1, &st[1]);
        (void)kos_task_status(2, &st[2]);
    } while (rc == 0 and (st[0].alive or st[1].alive or st[2].alive));
    arm("both servers are gone for good", rc == 0, rc);
    arm("each after three starts", st[0].deaths == 3u and st[1].deaths == 3u, static_cast<int>(st[0].deaths));
    client("a client above its server: answered, cut, answered by the next one", shared->row[0]);
    client("a client below its server: the same", shared->row[3]);
    server("a server below its client: answered, then refused once it is gone", shared->row[1]);
    server("a server above its client: the same", shared->row[2]);
    anyorder::Row const& alone = shared->row[4];
    arm("a task is served by itself", alone.calls == 1u and alone.answer[0] == ANSWERED and alone.answer[1] == 4,
        alone.answer[1]);
    char m[64];
    ksnprintf(m, sizeof(m), "[anyorder] PASS (%d arms)\n", g_arms);
    kos::print(m);
    return 0;
}
