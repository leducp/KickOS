// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The watcher of an ampstop image: asleep in the common wait, it notes each other node whose stop
// wakes it.

#include "rows.h"

using namespace ampstop;

int main()
{
    Row* const region = rows();
    if (region == nullptr)
    {
        return 1;
    }
    uint32_t stop_of[NODES] = {};
    for (uint32_t node = 0; node < NODES; node++)
    {
        if (node == SELF)
        {
            continue;
        }
        char name[16];
        (void)snprintf(name, sizeof(name), "/amp/node%u", static_cast<unsigned>(node));
        stop_of[node] = kos_grant_watch(name);
        if (stop_of[node] == 0u)
        {
            return 1;
        }
    }
    kos_cap_t const events = kos_grant_notify("/self/events");
    set(&region[SELF].watching, 1u);
    while (true)
    {
        uint32_t bits = 0;
        if (kos_notify_wait(events, ~0u, KOS_NEVER, &bits) != 0)
        {
            return 1;
        }
        uint32_t told = get(&region[SELF].told);
        for (uint32_t node = 0; node < NODES; node++)
        {
            if ((bits & stop_of[node]) != 0u)
            {
                told = told | (1u << node);
            }
        }
        set(&region[SELF].told, told);
    }
}
