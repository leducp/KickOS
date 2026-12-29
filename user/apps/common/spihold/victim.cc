// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A client that dies as main tells it to, and is started again under the same badge.

#include "spihold.h"

#include <kickos/kos.h>
#include <kickos/sys/driver_service.h> // trap

namespace
{
    constexpr uint8_t PRIO = 4;

    void answer(kos_reply_t reply, int32_t rc)
    {
        struct spihold::Outcome const out = {rc, kos_monotonic_now().ns};
        (void)kos_reply(reply, &out, sizeof(out));
    }

    // Ends the task `arg` ms from now, wherever its other thread is.
    void bomb(void* arg)
    {
        kos_sleep_for(kos_ms(static_cast<int64_t>(reinterpret_cast<intptr_t>(arg))));
        kickos::driver::trap();
    }

    void die_in(intptr_t ms)
    {
        if (not kos::thread::create(bomb, reinterpret_cast<void*>(ms), "bomb", PRIO).valid())
        {
            kos::print("[spihold] ERROR: the victim cannot die\n");
        }
    }

    // begin and one transfer, whose first byte is `first`.
    int32_t hold(struct kos_spi_device* device, int64_t ms, uint8_t first)
    {
        int32_t const rc = kos_spi_begin(device, spihold::in_ms(ms));
        if (rc != 0)
        {
            return rc;
        }
        return spihold::transfer(device, first);
    }
}

int main(int, char**)
{
    struct kos_spi_bus bus = {};
    struct kos_spi_device device = {};
    struct kos_spi_device slow = {};
    (void)spihold::open(&bus, &device, spihold::MAIN_HZ);
    (void)spihold::open(&bus, &slow, spihold::SLOW_HZ);
    while (true)
    {
        uint32_t fate = 0u;
        kos_reply_t reply = KOS_REPLY_NONE;
        (void)spihold::take("/svc/victim", &fate, &reply);
        if (fate == spihold::LIVING)
        {
            answer(reply, hold(&device, 900, 0u));
            (void)kos_spi_end(&device);
            continue;
        }
        if (fate == spihold::HOLDING)
        {
            answer(reply, hold(&device, spihold::VICTIM_MS, 0u));
            return 0;
        }
        if (fate == spihold::QUEUED)
        {
            answer(reply, hold(&device, 900, spihold::DOOM));
            die_in(60);
            kos_sleep_for(kos_ms(30));
            (void)spihold::transfer(&device);
        }
        if (fate == spihold::BEGINNING)
        {
            answer(reply, 0);
            die_in(40);
            (void)kos_spi_begin(&slow, spihold::in_ms(spihold::VICTIM_MS));
        }
        kos::print("[spihold] ERROR: the victim outlived its last call\n");
        return 1;
    }
}
