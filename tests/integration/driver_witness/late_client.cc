// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The client of the driver late, started ahead of it: a call shorter than the driver takes to start passes its
// deadline, and one with none waits for the driver. It calls five times so, then once more past the driver's
// end. Its own end ends the system: 0 where the five were answered and the sixth refused.

#include "clients.h"

namespace
{
    int32_t call(kos_cap_t ep, uint32_t* served, kos_monotonic_t until)
    {
        return kos_call(ep, served, 0u, sizeof(*served), until);
    }
}

int main(int, char**)
{
    kos_cap_t ep = KOS_CAP_NONE;
    if (kos_find_endpoint("/svc/late", &ep) != 0)
    {
        return 1;
    }
    uint32_t served = 0;
    int32_t const early = call(ep, &served, kos_after(kos_monotonic_now(), kos_ms(driver_witness::CALL_WAIT_MS)));
    printf("late: a short call answered %ld\n", static_cast<long>(early));
    if (early != -KOS_ETIMEDOUT)
    {
        return 1;
    }
    for (uint32_t k = 1; k <= 5u; k++)
    {
        int32_t const n = call(ep, &served, KOS_NEVER);
        if (n != static_cast<int32_t>(sizeof(served)))
        {
            printf("late: call %lu answered %ld, not served\n", static_cast<unsigned long>(k),
                   static_cast<long>(n));
            return 1;
        }
        printf("late: served %lu by /svc/late\n", static_cast<unsigned long>(served));
    }
    int32_t const n = call(ep, &served, KOS_NEVER);
    printf("late: call 6 answered %ld\n", static_cast<long>(n));
    if (n != -KOS_ECONNREFUSED)
    {
        return 1;
    }
    return 0;
}
