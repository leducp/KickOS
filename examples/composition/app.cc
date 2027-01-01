// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The app, the same on every board. It polls /svc/sensor and judges for itself whether the
// measurement is alive: a frozen or missing measurement is dead whether the sensor, its driver,
// the bus or the IPC path failed, and only the consumer can judge that end to end. The policy
// is this app's, not KickOS's. The golden gates and the Relax Kit captures read the lines it
// prints.

#include <kickos/sys.h>

#include "sample.h"

#include <stdint.h>
#include <stdio.h>

namespace
{
    constexpr uint64_t PERIOD_NS = 100000000ull; // 10 readings a second
    constexpr uint32_t CALL_TIMEOUT_US = 50000u;
    // Identical readings in a row: 2 s, longer than the slowest sensor here, a clock that
    // moves once a second.
    constexpr unsigned FROZEN_AFTER = 20u;
}

int main(int, char**)
{
    kos_cap_t sensor = KOS_CAP_NONE;
    if (kos_find_endpoint("/svc/sensor", &sensor) != 0)
    {
        return 1;
    }

    uint32_t last = 0;
    unsigned same = 0;
    // The sensor may not be up yet: the first call waits for it.
    kos_monotonic_t until = KOS_NEVER;
    while (true)
    {
        struct sample s = {};
        int32_t const n = kos_call(sensor, &s, 0u, sizeof(s), until);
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
            printf("sensor: %lu\n", static_cast<unsigned long>(s.value));
        }
        kos_sleep_for(kos_ns(PERIOD_NS));
        until = kos_after(kos_monotonic_now(), kos_us(CALL_TIMEOUT_US));
    }
}
