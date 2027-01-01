// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The second client: it exchanges a byte with its device again and again, whatever happens to the bus, and
// tells main what it has seen when main asks.

#include "i2cshare.h"

#include <kickos/apps/given.h>
#include <kickos/kos.h>

namespace
{
    void one_exchange(struct kos_i2c_device* device, uint8_t value, struct i2cshare::Tally* tally)
    {
        uint32_t xferred = 0u;
        int32_t const got = i2cshare::exchange(device, value % 8u, value, 500, &xferred);
        if (got == value)
        {
            tally->good++;
        }
        else if (got >= 0)
        {
            tally->wrong++;
        }
        else if (got == -KOS_EBUSY)
        {
            tally->busy++;
        }
        else
        {
            tally->failed++;
        }
    }
}

int main(int, char**)
{
    struct i2cshare::Tally tally = {};
    struct kos_i2c_bus bus = {};
    struct kos_i2c_device device = {};
    struct kos_i2c_device other = {};
    int32_t const rc = kos_i2c_bus_connect(&bus, "/svc/i2c");
    if (rc != 0)
    {
        return 1;
    }
    tally.refused = i2cshare::open(&bus, &other, i2cshare::MAIN_ADDR, i2cshare::PEER_HZ);
    tally.rate = i2cshare::open(&bus, &device, i2cshare::PEER_ADDR, i2cshare::PEER_HZ);
    struct kos_recv r = {};
    r.ep = kickos::apps::served("/svc/peer");
    uint8_t value = 0u;
    while (true)
    {
        r.until = i2cshare::in_ms(1);
        uint32_t asked = 0u;
        if (kos_recv(&asked, sizeof(asked), &r) == 0 and r.reply_to != KOS_REPLY_NONE)
        {
            (void)kos_reply(r.reply_to, &tally, sizeof(tally));
        }
        value++;
        one_exchange(&device, value, &tally);
    }
}
