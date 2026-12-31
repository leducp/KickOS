// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Both nodes of the pair switch an I2C controller of their own on and off, as fast as they can and at the
// same time. The resets of both are bits of one register, so a node that wrote over the other's change
// would have it find its controller still in reset, which kos_periph_enable answers -KOS_EIO, or out of it
// after a disable. Then node 1 crashes a driver of its own, and each life must find the controller as a
// reset leaves it.
//
// No controller here has a pin routed to it, and nothing goes on a bus.

#include <kickos/amp.h>
#include <kickos/apps/arm_count.h>
#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>

#include "shared.h"

#include <stdint.h>

namespace
{
    using namespace duoswitch;

    constexpr uint32_t SELF = KOS_AMP_SELF_NODE;
    constexpr int64_t PEER_MS = 5000;
    constexpr int64_t SWITCH_MS = 5000;
    constexpr int64_t LIFE_MS = 2000;

    char const* const MEETS[] = {"node 0 has node 1 beside it", "node 1 has node 0 beside it"};
    char const* const KEEPS[] = {"node 0 loses no enable", "node 1 loses no enable"};
    char const* const STOPS[] = {"node 0 loses no disable", "node 1 loses no disable"};
    kickos::apps::ArmCount harness("duoswitch");

    bool within(int64_t ms, Word const& word, uint32_t least)
    {
        kos_monotonic_t const limit = kos_after(kos_monotonic_now(), kos_ms(ms));
        while (word < least)
        {
            if (kos_monotonic_now().ns > limit.ns)
            {
                return false;
            }
            kos_sleep_for(kos_ms(1));
        }
        return true;
    }

    // The disable always resets the controller, so a mark left in it is gone also where the other node takes
    // it out of reset again. What tells is a read: a controller in reset reads 0 (measured), and one that is
    // out of it AFTER_RESET.
    void switch_often(uint32_t place, uint32_t volatile const* sar)
    {
        uint32_t rounds = 0u;
        uint32_t lost = 0u;
        uint32_t undone = 0u;
        int64_t worst = 0;
        kos_monotonic_t now = kos_monotonic_now();
        kos_monotonic_t const limit = kos_after(now, kos_ms(SWITCH_MS));
        while (now.ns < limit.ns)
        {
            int32_t const enable = kos_periph_enable(place);
            kos_monotonic_t const after = kos_monotonic_now();
            if (after.ns - now.ns > worst)
            {
                worst = after.ns - now.ns;
            }
            if (enable != 0)
            {
                lost++;
            }
            if (kos_periph_disable(place) != 0 or *sar != 0u)
            {
                undone++;
            }
            rounds++;
            now = kos_monotonic_now();
        }
        harness.note_rc("enables", rounds);
        harness.note_rc("the longest, in ns", worst);
        harness.note_rc("enables that were lost", lost);
        harness.note_rc("disables that were lost", undone);
        harness.check(rounds > 0u and lost == 0u, KEEPS[SELF]);
        harness.check(rounds > 0u and undone == 0u, STOPS[SELF]);
    }

    void crash_often()
    {
        Lives* const lives = kickos::apps::memory<Lives>("/shm/lives");
        for (uint32_t life = 0u; life < LIVES; life++)
        {
            lives->wanted = life + 1u;
            harness.check(within(LIFE_MS, lives->over, life + 1u), "a life of the driver has its controller");
            harness.note_rc("which held", static_cast<int64_t>(lives->found[life]));
            harness.check(lives->found[life] == AFTER_RESET, "as a reset leaves it");
            harness.check(lives->left[life] == LEFT, "and wrote it over");
        }
    }
}

int main(int, char** argv)
{
    Meet* const meet = kickos::apps::memory<Meet>("/shm/meet");
    kos_window const window = kickos::apps::device(argv[1]);
    meet->here[SELF] = 1u;
    harness.check(within(PEER_MS, meet->here[1u - SELF], 1u), MEETS[SELF]);
    switch_often(window.place,
                 reinterpret_cast<uint32_t volatile const*>(static_cast<uint8_t*>(window.address) + IC_SAR));
    if (SELF == 0u)
    {
        meet->arms = static_cast<uint32_t>(harness.arms());
        meet->failures = static_cast<uint32_t>(harness.failures());
        meet->ended = 1u;
        return 0;
    }
    crash_often();
    harness.check(within(PEER_MS, meet->ended, 1u), "node 0 ends");
    harness.add(static_cast<int>(meet->arms), static_cast<int>(meet->failures));
    return harness.verdict();
}
