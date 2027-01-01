// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// twin <path>: a driver two tasks run. It answers each call with the index of its line `irq` among its
// device's lines, and with how many calls it has answered.

#include "twin.h"

#include <kickos/sys/errno.h>

namespace
{
    uint32_t g_answered = 0u;
}

int main(int, char** argv)
{
    kos_cap_t ep = KOS_CAP_NONE;
    kos_line_t line;
    if (kos_find_served(argv[1], &ep) != 0 or kos_find_irq("irq", &line) != 0)
    {
        return KOS_EACCES;
    }
    struct kos_recv r = {};
    r.until = KOS_NEVER;
    r.ep = ep;
    while (true)
    {
        int const received = kos_recv(nullptr, 0u, &r);
        if (received != 0)
        {
            return -received;
        }
        // A plain send waits for no answer.
        if (r.reply_to == KOS_REPLY_NONE)
        {
            continue;
        }
        driver_witness::TwinAnswer const answer = {line.index, g_answered + 1u};
        int const rc = kos_reply(r.reply_to, &answer, sizeof(answer));
        if (rc == 0)
        {
            g_answered++;
        }
        else if (rc != -KOS_ESRCH)
        {
            return -rc;
        }
    }
}
