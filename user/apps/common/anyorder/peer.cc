// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// peer <client, server or alone> <the path it serves> <the other's path> <its row>. The two tasks of a pair take turns: the
// client calls its server, then serves one call of it. No call has a deadline.
//
// The server's first instance ends holding its second request. Its second one goes on until the client, which is not
// restarted, has ended. Its third one starts after that.
//
// alone is its own client: one thread calls, then writes standard output, and another serves both.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "anyorder.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace
{
    constexpr uint32_t TURNS = 3u;

    int32_t call(kos_cap_t other, anyorder::Row* row)
    {
        uint32_t word = 0u;
        int32_t const n = kos_call(other, &word, sizeof(word), sizeof(word), KOS_NEVER);
        if (row->calls < anyorder::CALLS)
        {
            row->answer[row->calls] = n;
        }
        row->calls++;
        return n;
    }

    kos_reply_t request(kos_cap_t own)
    {
        uint32_t word = 0u;
        struct kos_recv r = {};
        r.until = KOS_NEVER;
        r.ep = own;
        int const rc = kos_recv(&word, sizeof(word), &r);
        if (rc != 0)
        {
            exit(-rc);
        }
        return r.reply_to;
    }

    void serve_one(kos_cap_t own)
    {
        uint32_t const word = 1u;
        int const rc = kos_reply(request(own), &word, sizeof(word));
        if (rc != 0)
        {
            exit(-rc);
        }
    }

    void client(kos_cap_t own, kos_cap_t other, anyorder::Row* row)
    {
        uint32_t turns = 0u;
        while (turns < TURNS)
        {
            if (call(other, row) > 0)
            {
                serve_one(own);
                turns++;
            }
        }
    }

    void server(kos_cap_t own, kos_cap_t other, anyorder::Row* row)
    {
        if (row->starts == 1u)
        {
            serve_one(own);
            (void)call(other, row);
            (void)request(own);
            exit(1);
        }
        while (row->calls < TURNS)
        {
            serve_one(own);
            (void)call(other, row);
        }
        (void)call(other, row);
    }

    // A thread does not reach the stack of its creator on every board.
    kos_cap_t g_own = KOS_CAP_NONE;

    void receiver(void*)
    {
        serve_one(g_own);
        (void)request(g_own);
    }

    int alone(kos_cap_t own, kos_cap_t other, anyorder::Row* row)
    {
        g_own = own;
        auto const t = kos::thread::create(receiver, nullptr, "receiver", kos_self()->priority);
        if (not t.valid())
        {
            return -t.error();
        }
        (void)call(other, row);
        row->answer[1] = kos_send(KOS_CAP_STDOUT, "line", 4u, KOS_NEVER);
        return t.join();
    }
}

int main(int, char** argv)
{
    kos_cap_t const own = kickos::apps::served(argv[2]);
    kos_cap_t const other = kickos::apps::endpoint(argv[3]);
    anyorder::Row* const row = &kickos::apps::memory<anyorder::Shared>("/shm/anyorder")->row[atoi(argv[4])];
    row->starts++;
    if (strcmp(argv[1], "client") == 0)
    {
        client(own, other, row);
    }
    else if (strcmp(argv[1], "alone") == 0)
    {
        return alone(own, other, row);
    }
    else
    {
        server(own, other, row);
    }
    return 0;
}
