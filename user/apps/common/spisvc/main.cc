// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI class over a bus another program serves: connect, two sizes of transfer, a refusal, close.

#include <kickos/kos.h>
#include <kickos/driver/spi.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <stdlib.h>

namespace
{
    int g_arms = 0;

    void arm(char const* what, bool ok, int32_t got)
    {
        char m[96];
        if (not ok)
        {
            ksnprintf(m, sizeof(m), "[spisvc] ERROR: %s (%d)\n", what, static_cast<int>(got));
            kos::print(m);
            exit(1);
        }
        g_arms++;
        ksnprintf(m, sizeof(m), "[spisvc] ok - %s\n", what);
        kos::print(m);
    }

    kos_monotonic_t soon()
    {
        return kos_after(kos_monotonic_now(), kos_ms(500));
    }

    bool complemented(struct kos_spi_device* device, uint32_t len)
    {
        static unsigned char buf[KOS_SPI_XFER_MAX];
        for (uint32_t i = 0u; i < len; i++)
        {
            buf[i] = static_cast<unsigned char>(i);
        }
        struct kos_bus_seg const seg = {static_cast<uint16_t>(len), 0u, 0u};
        if (kos_spi_transfer(device, &seg, 1u, buf, len, soon()) != static_cast<int32_t>(len))
        {
            return false;
        }
        for (uint32_t i = 0u; i < len; i++)
        {
            if (buf[i] != static_cast<unsigned char>(~i))
            {
                return false;
            }
        }
        return true;
    }
}

int main(int, char**)
{
    struct kos_spi_bus bus = {};
    int32_t rc = kos_spi_bus_connect(&bus, "/svc/none");
    arm("a path nobody serves is refused", rc == -KOS_ENOENT, rc);
    rc = kos_spi_bus_connect(&bus, "/svc/spi");
    arm("bus open", rc == 0, rc);

    struct kos_spi_device device = {};
    struct kos_spi_device_config device_cfg = {};
    device_cfg.hz = 1000000u;
    rc = kos_spi_device_open(&device, &bus, &device_cfg);
    arm("the rate is the server's answer", rc == 500000, rc);
    arm("one byte", complemented(&device, 1u), 0);
    arm("the longest transfer", complemented(&device, KOS_SPI_XFER_MAX), 0);

    rc = kos_spi_begin(&device, soon());
    arm("a server with no hold endpoint takes no transaction", rc == -KOS_ENOTSUP, rc);

    rc = kos_spi_bus_close(&bus);
    arm("bus close", rc == 0, rc);
    unsigned char byte = 0u;
    struct kos_bus_seg const seg = {1u, 0u, 0u};
    rc = kos_spi_transfer(&device, &seg, 1u, &byte, 1u, soon());
    arm("a transfer on the closed bus is refused", rc == -KOS_EINVAL, rc);

    char m[64];
    ksnprintf(m, sizeof(m), "[spisvc] PASS (%d arms)\n", g_arms);
    kos::print(m);
    return 0;
}
