// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The client of the driver late: it calls five times with no retry, each call shorter than the driver
// takes to start, then once more past the driver's end. Its own end ends the system: 0 where the five were
// answered and the sixth refused.

#include "clients.h"

namespace
{
    constexpr int64_t LAST_CALL_MS = 5000;

    int32_t call(kos_cap_t ep, uint32_t* served, int64_t wait_ms)
    {
        return kos_call(ep, served, 0u, sizeof(*served), kos_after(kos_monotonic_now(), kos_ms(wait_ms)));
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
    for (uint32_t k = 1; k <= 5u; k++)
    {
        int32_t const n = call(ep, &served, driver_witness::CALL_WAIT_MS);
        if (n != static_cast<int32_t>(sizeof(served)))
        {
            printf("late: call %lu answered %ld, not served\n", static_cast<unsigned long>(k),
                   static_cast<long>(n));
            return 1;
        }
        printf("late: served %lu by /svc/late\n", static_cast<unsigned long>(served));
    }
    int32_t const n = call(ep, &served, LAST_CALL_MS);
    printf("late: call 6 answered %ld\n", static_cast<long>(n));
    if (n != -KOS_ECONNREFUSED)
    {
        return 1;
    }
    return 0;
}
