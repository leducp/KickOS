// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Blinks the pins of /dev/gpio0, the board's LED where it has one, ten times, reads them back at
// each edge, then closes them and ends. The open asks the kernel; every edge and every read is one
// access to the port, with no system call.

#include <kickos/driver/gpio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <stdio.h>

namespace
{
    constexpr int CYCLES = 10;
    constexpr uint64_t EDGE_NS = 200000000ull; // 0.2 s per edge -> ~2.5 Hz

    // 1 or 0 where every pin of the handle reads so, -1 where they differ.
    int level(struct kos_gpio const& g)
    {
        uint32_t const pins = kos_gpio_read(&g);
        if (pins == g.mask)
        {
            return 1;
        }
        if (pins == 0u)
        {
            return 0;
        }
        return -1;
    }

    void settle()
    {
        kos_sleep_for(kos_ns(EDGE_NS));
    }
}

int main(int, char**)
{
    struct kos_gpio g;
    int const unknown = kos_gpio_open(&g, "/dev/gpio99", nullptr);
    if (unknown == -KOS_ENOENT)
    {
        printf("[gpioblink] a name the board has not is refused\n");
    }
    else
    {
        printf("[gpioblink] ERROR: a name the board has not answered rc %d\n", unknown);
    }

    struct kos_gpio_mode mode = {};
    mode.direction = KOS_GPIO_OUTPUT;
    mode.level = 1;
    int const opened = kos_gpio_open(&g, "/dev/gpio0", &mode);
    if (opened != 0)
    {
        printf("[gpioblink] ERROR: open rc %d\n", opened);
        return 1;
    }
    settle();
    printf("[gpioblink] driving /dev/gpio0, started at 1, readback=%d\n", level(g));
    bool ok = level(g) == 1;

    for (int i = 0; i < CYCLES; i++)
    {
        kos_gpio_set(&g, g.mask);
        settle();
        int const r1 = level(g);
        kos_gpio_clear(&g, g.mask);
        settle();
        int const r0 = level(g);
        printf("[gpioblink] cycle %d led=1 readback=%d / led=0 readback=%d\n", i, r1, r0);
        if (r1 != 1 or r0 != 0)
        {
            ok = false;
        }
    }

    kos_gpio_toggle(&g, g.mask);
    settle();
    int const t1 = level(g);
    kos_gpio_toggle(&g, g.mask);
    settle();
    int const t0 = level(g);
    kos_gpio_write(&g, g.mask, UINT32_MAX);
    settle();
    int const w1 = level(g);
    kos_gpio_write(&g, g.mask, 0u);
    settle();
    int const w0 = level(g);
    printf("[gpioblink] toggle readback=%d,%d write readback=%d,%d\n", t1, t0, w1, w0);
    if (t1 != 1 or t0 != 0 or w1 != 1 or w0 != 0)
    {
        ok = false;
    }

    int const closed = kos_gpio_close(&g);
    if (closed != 0)
    {
        printf("[gpioblink] ERROR: close rc %d\n", closed);
        ok = false;
    }
    if (not ok)
    {
        printf("[gpioblink] FAIL (the pins did not track the drive)\n");
        return 1;
    }
    printf("[gpioblink] PASS (%d cycles, readback ok)\n", CYCLES);
    return 0;
}
