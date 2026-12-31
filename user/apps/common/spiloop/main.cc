// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// /dev/spi0 with MOSI wired to MISO: every transfer must read back what it sent, the longest one at
// the fastest rate the controller has. SPILOOP_LOCAL says that the task drives the controller itself, and so
// that the longest is more than a served bus takes, with no deadline.

#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>

#include <kickos/apps/spi_loopback.h>
#include <kickos/driver/spi.h>

#include <stdint.h>
#include <string.h>

namespace
{
    constexpr uint32_t WORKING_HZ = 1000000u;
    constexpr uint32_t PAST_THE_FASTEST_HZ = 1000000000u;

#if SPILOOP_LOCAL
    constexpr uint32_t LONGEST = 4096u;
#else
    constexpr uint32_t LONGEST = KOS_SPI_SERVED_LEN_MAX;
#endif
    unsigned char g_sent[LONGEST];
    unsigned char g_got[LONGEST];

    kos_monotonic_t deadline()
    {
#if SPILOOP_LOCAL
        return KOS_NEVER;
#else
        return kickos::apps::spi_loopback::soon();
#endif
    }

    int32_t open_at(struct kos_spi_device* dev, struct kos_spi_bus* bus, uint32_t hz)
    {
        struct kos_spi_device_config cfg = {};
        cfg.hz = hz;
        cfg.word_bits = 8u;
        cfg.cs = 0u;
        int32_t const rc = kos_spi_device_open(dev, bus, &cfg);
        char m[64];
        ksnprintf(m, sizeof(m), "[spiloop] bit clock %u Hz\n", static_cast<unsigned>(dev->hz));
        kos::print(m);
        return rc;
    }

    void longest(kickos::apps::spi_loopback::Run* run, struct kos_spi_device* dev)
    {
        for (uint32_t i = 0u; i < LONGEST; i++)
        {
            g_sent[i] = static_cast<unsigned char>((i >> 8) ^ i ^ 0x5Au);
            g_got[i] = 0u;
        }
        int32_t const rc = kos_spi_transfer(dev, g_sent, g_got, LONGEST, deadline());
        run->report("longest transfer", rc, memcmp(g_sent, g_got, LONGEST) == 0);
    }
}

int main(int, char**)
{
    kickos::apps::spi_loopback::Run run("spiloop");
    struct kos_spi_bus bus = {};
#if SPILOOP_LOCAL
    run.report("bus open", kos_spi_bus_open(&bus, "/dev/spi0", nullptr), true);
#else
    run.report("bus connect", kos_spi_bus_connect(&bus, "/dev/spi0"), true);
#endif
    struct kos_spi_device dev = {};
    run.report("device open", open_at(&dev, &bus, WORKING_HZ), true);
    run.transfers(&dev);
    longest(&run, &dev);
    run.report("device open at the fastest", open_at(&dev, &bus, PAST_THE_FASTEST_HZ), true);
    longest(&run, &dev);
    run.report("bus close", kos_spi_bus_close(&bus), true);
    return run.verdict();
}
