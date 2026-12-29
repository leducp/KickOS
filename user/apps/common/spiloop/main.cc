// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// /dev/spi0 with MOSI wired to MISO: every transfer must read back what it sent, the longest one at
// the fastest rate the controller has. SPILOOP_LOCAL says that the task drives the controller itself.

#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>

#include <kickos/apps/spi_loopback.h>
#include <kickos/apps/spi_own_line.h>
#include <kickos/driver/spi.h>

#include <stdint.h>

namespace
{
    constexpr uint32_t WORKING_HZ = 1000000u;
    constexpr uint32_t PAST_THE_FASTEST_HZ = 1000000000u;

    // The status a step reports: 0 for a rate, the refusal otherwise.
    int32_t open_at(struct kos_spi_device* dev, struct kos_spi_bus* bus, uint32_t hz)
    {
        struct kos_spi_device_config cfg = {};
        cfg.hz = hz;
        cfg.word_bits = 8u;
        cfg.cs = 0u;
        int32_t const rate = kos_spi_device_open(dev, bus, &cfg);
        char m[64];
        ksnprintf(m, sizeof(m), "[spiloop] bit clock %d Hz\n", static_cast<int>(rate));
        kos::print(m);
        if (rate < 0)
        {
            return rate;
        }
        return 0;
    }

    void longest(kickos::apps::spi_loopback::Run* run, struct kos_spi_device* dev)
    {
        unsigned char buf[KOS_SPI_XFER_MAX];
        for (uint32_t i = 0u; i < sizeof(buf); i++)
        {
            buf[i] = static_cast<unsigned char>(i ^ 0x5Au);
        }
        struct kos_bus_seg const seg = {static_cast<uint16_t>(sizeof(buf)), 0u, 0u};
        int32_t const n = kos_spi_transfer(dev, &seg, 1u, buf, sizeof(buf), kickos::apps::spi_loopback::deadline());
        bool echoed = true;
        for (uint32_t i = 0u; i < sizeof(buf); i++)
        {
            if (buf[i] != static_cast<unsigned char>(i ^ 0x5Au))
            {
                echoed = false;
            }
        }
        run->report("longest transfer", kickos::apps::spi_loopback::xfer_rc(n, sizeof(buf)), echoed);
    }
}

int main(int, char**)
{
    kickos::apps::spi_loopback::Run run("spiloop");
    struct kos_spi_bus bus = {};
#if SPILOOP_LOCAL
    struct kos_spi_bus_config cfg = {};
    run.report("own line", kickos::apps::spi_own_line(&cfg), true);
    run.report("bus open", kos_spi_bus_open(&bus, "/dev/spi0", &cfg), true);
#else
    run.report("bus open", kos_spi_bus_connect(&bus, "/dev/spi0"), true);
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
