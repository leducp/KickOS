// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The task running testtwin twice: it calls its two instances in turn, each answering with the
// index of its own line 0. Its end ends the system.

#include "clients.h"

int main(int, char**)
{
    char const* const paths[] = {"/svc/first", "/svc/second"};
    for (uint32_t round = 0; round < 3u; round++)
    {
        for (char const* const path : paths)
        {
            uint32_t index = 0;
            int32_t const n =
                kos_call(kos_grant_endpoint(path), &index, 0u, sizeof(index),
                         kos_after(kos_monotonic_now(), kos_ms(driver_witness::CALL_WAIT_MS)));
            if (n != static_cast<int32_t>(sizeof(index)))
            {
                printf("twins: FAIL: %s answered %ld\n", path, static_cast<long>(n));
                return 1;
            }
            printf("twins: round %lu, %s drives line index %lu\n", static_cast<unsigned long>(round), path,
                   static_cast<unsigned long>(index));
        }
    }
    return 0;
}
