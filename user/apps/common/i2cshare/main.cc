// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What two clients of one served I2C bus may rely on: each reaches its own device and not the other's, a device
// that holds the bus costs its own client a deadline and the bus one refusal, and a service that died and was
// started again goes on with the devices they opened before. peer uses the bus all along.

#include "i2cshare.h"

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>

#include <stdlib.h>

namespace
{
    using i2cshare::exchange;
    using i2cshare::Tally;

    constexpr int64_t MS = 1000000;
    constexpr int DEATHS = 4; // one more than its restarts

    int g_fails = 0;
    int g_arms = 0;
    uint32_t g_xferred = 0u;

    void verdict(char const* what, bool ok, int32_t got)
    {
        char const* word = "ok -";
        if (not ok)
        {
            word = "ERROR:";
            g_fails++;
        }
        g_arms++;
        char m[112];
        ksnprintf(m, sizeof(m), "[i2cshare] %s %s (%d)\n", word, what, static_cast<int>(got));
        kos::print(m);
    }

    void equal(char const* what, int32_t got, int32_t want)
    {
        verdict(what, got == want, got);
    }

    Tally peer()
    {
        union
        {
            uint32_t ask;
            Tally tally;
        } msg = {};
        int32_t const rc = kos_call(kickos::apps::endpoint("/svc/peer"), &msg, sizeof(msg.ask), sizeof(msg),
                                    i2cshare::in_ms(2000));
        if (rc != static_cast<int32_t>(sizeof(msg.tally)))
        {
            verdict("peer answers", false, rc);
            return {};
        }
        return msg.tally;
    }

    // peer exchanged bytes since `before`, 50 ms being time for several.
    void peer_goes_on(Tally const& before)
    {
        kos_sleep_for(kos_ms(50));
        uint32_t const more = peer().good - before.good;
        verdict("peer goes on with its own device", more >= 3u, static_cast<int32_t>(more));
    }

    void held_bus(struct kos_i2c_device* device)
    {
        uint32_t const before = peer().busy;
        kos_monotonic_t const from = kos_monotonic_now();
        equal("a device that holds the clock", exchange(device, i2cshare::MUTE, 0u, 30, &g_xferred), -KOS_ETIMEDOUT);
        int64_t const took = (kos_monotonic_now().ns - from.ns) / MS;
        verdict("is given up at the deadline", took >= 30 and took < 100, static_cast<int32_t>(took));
        // The next request finds the bus held, and is peer's or main's.
        int32_t rc = exchange(device, 1u, 0x11u, 500, &g_xferred);
        uint32_t busy = 0u;
        if (rc == -KOS_EBUSY)
        {
            busy = 1u;
            rc = exchange(device, 1u, 0x11u, 500, &g_xferred);
        }
        equal("the bus is free again", rc, 0x11);
        Tally const now = peer();
        equal("one request alone was told it was held", static_cast<int32_t>(busy + now.busy - before), 1);
        peer_goes_on(now);
    }
}

int main(int, char**)
{
    struct kos_i2c_bus bus = {};
    struct kos_i2c_device device = {};
    struct kos_i2c_device other = {};
    equal("connect", kos_i2c_bus_connect(&bus, "/svc/i2c"), 0);
    equal("main's device opens", i2cshare::open(&bus, &device, i2cshare::MAIN_ADDR, i2cshare::MAIN_HZ),
          static_cast<int32_t>(i2cshare::MAIN_HZ));
    equal("peer's does not", i2cshare::open(&bus, &other, i2cshare::PEER_ADDR, i2cshare::MAIN_HZ), -KOS_EACCES);
    Tally const first = peer();
    equal("peer's opens for peer", first.rate, static_cast<int32_t>(i2cshare::PEER_HZ));
    equal("main's does not", first.refused, -KOS_EACCES);
    equal("a byte written and read back", exchange(&device, 3u, 0x5Au, 500, &g_xferred), 0x5A);
    equal("counted whole", static_cast<int32_t>(g_xferred), 4);
    held_bus(&device);

    for (int death = 1; death <= DEATHS; death++)
    {
        Tally const before = peer();
        equal("the service dies in a transfer", exchange(&device, i2cshare::CRASH, 0u, 500, &g_xferred), -KOS_EPIPE);
        if (death == DEATHS)
        {
            break;
        }
        equal("the next one, with no new device open", exchange(&device, 5u, 0x77u, 900, &g_xferred), 0x77);
        peer_goes_on(before);
        if (death == DEATHS - 1)
        {
            Tally const last = peer();
            equal("no byte of peer's was wrong", static_cast<int32_t>(last.wrong), 0);
            equal("and none of its transfers failed", static_cast<int32_t>(last.failed), 0);
        }
    }
    kos_sleep_for(kos_ms(20));
    equal("a dead service", exchange(&device, 5u, 0x77u, 500, &g_xferred), -KOS_ECONNREFUSED);
    if (g_fails != 0)
    {
        exit(1);
    }
    char m[48];
    ksnprintf(m, sizeof(m), "[i2cshare] PASS (%d arms)\n", g_arms);
    kos::print(m);
    return 0;
}
