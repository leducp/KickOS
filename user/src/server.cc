// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/sys/server.h>

#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdlib.h>
#include <string.h>

void kos_server_open(struct kos_server* s, char const* path)
{
    *s = {};
    s->in.until = KOS_NEVER;
    int const rc = kos_find_served(path, &s->in.ep);
    if (rc != 0)
    {
        exit(-rc);
    }
}

void kos_server_next(struct kos_server* s, void* msg, size_t size)
{
    int const rc = kos_reply_recv(s->client, msg, s->answer, size, &s->in);
    if (rc == -KOS_ECANCELED)
    {
        kos_thread_exit(0);
    }
    if (rc != 0 and rc != -KOS_ETIMEDOUT and rc != -KOS_EAGAIN)
    {
        exit(-rc);
    }
    s->client = s->in.reply_to;
    s->answer = 0u;
}

int32_t kos_request_deadline(void const* at, uint32_t max_ms, kos_monotonic_t* until)
{
    memcpy(until, at, sizeof(*until));
    // One reading for both: it is a system call on many chips.
    int64_t const now = kos_monotonic_now().ns;
    if (until->ns > now + int64_t{max_ms} * 1000000)
    {
        return -KOS_EINVAL;
    }
    if (until->ns <= now)
    {
        return -KOS_ETIMEDOUT;
    }
    return 0;
}
