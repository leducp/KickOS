// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Probes every 7-bit address that UM10204 Rev.7 sec.3.1.12 leaves unreserved and prints each
// device that answers. An empty bus is a pass.
//
// The composition grants the interrupt lines as roles irq0, irq1 and so on, in the chip's order.

#include <kickos/driver/i2c.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <stdlib.h>

namespace
{
    constexpr char BUS[] = "/dev/i2c0";
    constexpr uint16_t FIRST = 0x08u;
    constexpr uint16_t LAST = 0x77u;
    constexpr uint32_t RATE_HZ = 100000u;
    constexpr int64_t PROBE_MS = 20;

    void say(char const* m)
    {
        kos::print(m);
    }

    // Watches each granted line onto bit 0 of one notification. Returns the count or a -kos_errno.
    int lines_of(struct kos_i2c_bus_config* cfg)
    {
        int count = 0;
        for (unsigned i = 0u; i < KOS_I2C_LINES_MAX; i++)
        {
            cfg->irq[i] = KOS_CAP_NONE;
        }
        cfg->notify = KOS_CAP_NONE;
        cfg->notify_bit = 0u;
        for (unsigned i = 0u; i < KOS_I2C_LINES_MAX; i++)
        {
            char role[8];
            ksnprintf(role, sizeof(role), "irq%u", i);
            kos_line_t const line = kos_grant_irq(role);
            if (line.cap == KOS_CAP_NONE)
            {
                break;
            }
            if (count == 0)
            {
                int const made = kos_notify_create(&cfg->notify);
                if (made != 0)
                {
                    return made;
                }
            }
            int const watched = kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, line.cap, cfg->notify, 0, nullptr);
            if (watched != 0)
            {
                return watched;
            }
            cfg->irq[i] = line.cap;
            count++;
        }
        return count;
    }
}

int main(int, char**)
{
    char m[96];
    struct kos_i2c_bus_config cfg;
    int const lines = lines_of(&cfg);
    if (lines < 0)
    {
        ksnprintf(m, sizeof(m), "[i2cscan] ERROR: the bus's lines rc %d\n", lines);
        say(m);
        exit(1);
    }

    struct kos_i2c_bus bus;
    int32_t const opened = kos_i2c_bus_open(&bus, BUS, &cfg);
    ksnprintf(m, sizeof(m), "[i2cscan] %s with %d lines: open rc %d\n", BUS, lines, static_cast<int>(opened));
    say(m);
    if (opened != 0)
    {
        say("[i2cscan] FAIL\n");
        exit(1);
    }

    unsigned found = 0u;
    bool ok = true;
    for (uint16_t addr = FIRST; addr <= LAST; addr++)
    {
        struct kos_i2c_device_config where = {};
        where.hz = RATE_HZ;
        where.addr = addr;
        struct kos_i2c_device device;
        int32_t answer = kos_i2c_device_open(&device, &bus, &where);
        if (answer > 0)
        {
            answer = kos_i2c_probe(&device, kos_after(kos_monotonic_now(), kos_ms(PROBE_MS)));
        }
        if (answer == 1)
        {
            ksnprintf(m, sizeof(m), "[i2cscan] 0x%02x present\n", static_cast<unsigned>(addr));
            say(m);
            found++;
        }
        else if (answer != 0)
        {
            ksnprintf(m, sizeof(m), "[i2cscan] ERROR: 0x%02x rc %d\n", static_cast<unsigned>(addr),
                      static_cast<int>(answer));
            say(m);
            ok = false;
        }
    }

    int32_t const closed = kos_i2c_bus_close(&bus);
    if (closed != 0)
    {
        ksnprintf(m, sizeof(m), "[i2cscan] ERROR: close rc %d\n", static_cast<int>(closed));
        say(m);
        ok = false;
    }
    ksnprintf(m, sizeof(m), "[i2cscan] %u devices\n", found);
    say(m);
    if (not ok)
    {
        say("[i2cscan] FAIL\n");
        exit(1);
    }
    say("[i2cscan] PASS\n");
    exit(0);
}
