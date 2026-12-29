// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Two clients of one SPI bus service whose board wires one chip select. The composition gives it to the
// owner alone, and the intruder a device nothing selects: the owner transfers on its chip select, the
// intruder is refused it by a device open and by a transfer, then prints the verdict. Judged by
// tests/integration/check_spi_selects.sh.

#ifndef KICKOS_APPS_SPI_SELECTS_H
#define KICKOS_APPS_SPI_SELECTS_H

#include <stdint.h>

#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>

#include <kickos/driver/spi.h>

namespace kickos::apps::spi_selects
{
    constexpr uint8_t OWNED = 0u; // the board row's one chip select

    // How the board's engine opens a device.
    struct Profile
    {
        char const* tag;
        uint32_t hz;
    };

    class Run
    {
    public:
        explicit Run(Profile const& profile)
            : profile_(profile)
        {
        }

        void report(char const* what, bool ok, int32_t rc)
        {
            char s[112];
            char const* verdict = "PASS";
            if (not ok)
            {
                verdict = "FAIL";
                failures_++;
            }
            ksnprintf(s, sizeof(s), "[%s] %s: %s (rc=%d)\n", profile_.tag, what, verdict,
                      static_cast<int>(rc));
            kos::print(s);
        }

        bool bus_connect()
        {
            int32_t const rc = kos_spi_bus_connect(&bus_, "/dev/spi0");
            report("bus open", rc == 0, rc);
            return rc == 0;
        }

        // The achieved clock, or a negative kos_errno.
        int32_t device_open(struct kos_spi_device* dev, uint8_t cs)
        {
            struct kos_spi_device_config dcfg = {};
            dcfg.hz = profile_.hz;
            dcfg.cs = cs;
            dcfg.mode = 0u;
            dcfg.word_bits = 8u;
            return kos_spi_device_open(dev, &bus_, &dcfg);
        }

        int32_t transfer(struct kos_spi_device* dev)
        {
            unsigned char buf[1] = {0xA5u};
            struct kos_bus_seg seg = {1u, 0u, 0u};
            return kos_spi_transfer(dev, &seg, 1u, buf, 1u, kos_after(kos_monotonic_now(), kos_ms(500)));
        }

        bool failed() const
        {
            return failures_ != 0;
        }

        int verdict()
        {
            char s[48];
            if (failures_ != 0)
            {
                ksnprintf(s, sizeof(s), "[%s] FAIL (%d failed)\n", profile_.tag, failures_);
                kos::print(s);
                return 1;
            }
            ksnprintf(s, sizeof(s), "[%s] PASS\n", profile_.tag);
            kos::print(s);
            return 0;
        }

    private:
        Profile const profile_;
        struct kos_spi_bus bus_ = {};
        int failures_ = 0;
    };

    inline int owner(Profile const& profile)
    {
        Run r(profile);
        if (r.bus_connect())
        {
            struct kos_spi_device dev = {};
            int32_t const hz = r.device_open(&dev, OWNED);
            r.report("owner opens its chip select", hz > 0, hz);
            if (hz > 0)
            {
                int32_t const n = r.transfer(&dev);
                r.report("owner transfers on its chip select", n == 1, n);
            }
        }
        if (r.failed())
        {
            return 1;
        }
        return 0;
    }

    inline int intruder(Profile const& profile)
    {
        Run r(profile);
        if (r.bus_connect())
        {
            struct kos_spi_device own = {};
            int32_t const hz = r.device_open(&own, KOS_SPI_CS_NONE);
            r.report("intruder opens a device with none", hz > 0, hz);
            struct kos_spi_device stolen = {};
            int32_t const taken = r.device_open(&stolen, OWNED);
            r.report("intruder is refused the owner's chip select", taken == -KOS_EACCES, taken);
            // A handle naming it, as a client that skips the open would send it.
            stolen = own;
            stolen.cs = OWNED;
            int32_t const n = r.transfer(&stolen);
            r.report("intruder is refused a transfer on it", n == -KOS_EACCES, n);
        }
        return r.verdict();
    }
}

#endif
