// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The client of two instances of the driver twin: it calls each in turn. Its end ends the system.

#include "clients.h"
#include "twin.h"

int main(int, char**)
{
    char const* const paths[] = {"/svc/first", "/svc/second"};
    for (uint32_t round = 1; round <= 3u; round++)
    {
        for (char const* const path : paths)
        {
            kos_cap_t ep = KOS_CAP_NONE;
            if (kos_find_endpoint(path, &ep) != 0)
            {
                printf("twins: FAIL: no use of %s\n", path);
                return 1;
            }
            driver_witness::TwinAnswer answer = {};
            int32_t const n = kos_call(ep, &answer, 0u, sizeof(answer),
                                       kos_after(kos_monotonic_now(), kos_ms(driver_witness::CALL_WAIT_MS)));
            if (n != static_cast<int32_t>(sizeof(answer)))
            {
                printf("twins: FAIL: %s answered %ld\n", path, static_cast<long>(n));
                return 1;
            }
            printf("twins: %s, line index %lu, call %lu\n", path, static_cast<unsigned long>(answer.line_index),
                   static_cast<unsigned long>(answer.answered));
        }
    }
    return 0;
}
