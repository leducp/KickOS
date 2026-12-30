// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One caller of an ampstop image, `args: [<index>]`: with no deadline, a call or a send to each
// node that is about to stop.

#include "rows.h"

#include <stdlib.h>

using namespace ampstop;

int main(int argc, char** argv)
{
    Row* const region = rows();
    if (argc < 2 or region == nullptr)
    {
        return 1;
    }
    uint32_t const index = static_cast<uint32_t>(atoi(argv[1]));
    if (index >= CALLERS)
    {
        return 1;
    }
    while (true)
    {
        for (uint32_t node = 0; node < NODES; node++)
        {
            uint32_t* const word = &region[SELF].caller[node][index];
            if (node == SELF or get(word) != 0u or (get(&region[SELF].go) & (1u << node)) == 0u)
            {
                continue;
            }
            // Behind the first caller's call, which is the one the node receives and keeps: a send
            // it received would end.
            if (index != 0u and get(&region[SELF].caller[node][0]) == 0u)
            {
                continue;
            }
            set(word, ENTERED);
            int32_t const rc = keep(crossing(node), (index & 1u) != 0u, KOS_NEVER);
            set(word, ENDED + (static_cast<uint32_t>(-rc) & 0xFFFFu));
        }
        kos_sleep_for(kos_ns(POLL_NS));
    }
}
