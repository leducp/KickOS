// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The restart witness's app: examples/composition/app.cc's calls and decisions, each reading
// printed with the endpoint it came from, so above one core a foreign line ending in a digit
// cannot complete a reading across a split.

#include <kickos/sys.h>

#include "sample.h"

#include <stdint.h>
#include <stdio.h>

namespace
{
    constexpr int64_t PERIOD_MS = 100; // 10 readings a second
    // A call made as an instance ends waits for the restarted one, so this bounds a restart.
    constexpr int64_t CALL_WAIT_MS = 5000;
    // Identical readings in a row: 2 s, longer than the slowest sensor here, a clock that
    // moves once a second.
    constexpr unsigned FROZEN_AFTER = 20u;
}

extern "C" void witness_own_claim(char const* task, uint32_t id);
extern "C" void witness_own_check(char const* task, uint32_t id);

int main(int, char**)
{
    witness_own_claim("app", 3u);
    kos_cap_t sensor = KOS_CAP_NONE;
    if (kos_find_endpoint("/svc/sensor", &sensor) != 0)
    {
        return 1;
    }

    uint32_t last = 0;
    unsigned same = 0;
    while (true)
    {
        struct sample s = {};
        int32_t const n =
            kos_call(sensor, &s, 0u, sizeof(s), kos_after(kos_monotonic_now(), kos_ms(CALL_WAIT_MS)));
        // No answer is ever a park: each code says what became of the request. A motor
        // controller would brake on both.
        if (n == -KOS_EPIPE)
        {
            printf("sensor: died holding the request\n");
        }
        else if (n == -KOS_ECONNREFUSED)
        {
            printf("sensor: not served\n");
        }
        else if (n != static_cast<int32_t>(sizeof(s)))
        {
            printf("sensor: no reading (%d)\n", static_cast<int>(n));
        }
        else if (s.error != 0)
        {
            printf("sensor: no reading (%d)\n", static_cast<int>(s.error));
        }
        else if (s.value == last)
        {
            same++;
            if (same == FROZEN_AFTER)
            {
                printf("sensor: measurement frozen at %lu\n", static_cast<unsigned long>(s.value));
            }
        }
        else
        {
            same = 0;
            last = s.value;
            witness_own_check("app", 3u);
            printf("sensor: %lu from /svc/sensor\n", static_cast<unsigned long>(s.value));
        }
        kos_sleep_for(kos_ms(PERIOD_MS));
    }
}
