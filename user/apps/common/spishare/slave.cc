// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The task that drives a bus itself. It reads the flash of the shared bus as the others do, then runs its
// own bus, which reads zeros, while they still hold the shared one.

#include "spishare.h"

#include <kickos/apps/spi_own_line.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>

int main(int, char**)
{
    spishare::Eeprom eeprom;
    eeprom.identities(3u, 0);

    struct kos_spi_bus_config cfg = {};
    struct kos_spi_bus own = {};
    struct kos_spi_device device = {};
    struct kos_spi_device_config device_cfg = {};
    device_cfg.hz = 5000000u;
    device_cfg.cs = KOS_SPI_CS_NONE;
    int32_t rc = kickos::apps::spi_own_line(&cfg);
    if (rc == 0)
    {
        rc = kos_spi_bus_open(&own, "/dev/spi1", &cfg);
    }
    if (rc == 0)
    {
        rc = kos_spi_device_open(&device, &own, &device_cfg);
    }
    uint32_t cycles = 0u;
    int64_t longest = 0;
    while (rc > 0 and cycles < 100u)
    {
        uint8_t buf[32] = {0xFFu};
        struct kos_bus_seg const seg = {sizeof(buf), 0u, 0u};
        kos_monotonic_t const began = kos_monotonic_now();
        kos::SpiTransaction const held(device, spishare::in_ms(20));
        rc = kos_spi_transfer(&device, &seg, 1u, buf, sizeof(buf), spishare::in_ms(20));
        int64_t const took = kos_monotonic_now().ns - began.ns;
        if (took > longest)
        {
            longest = took;
        }
        if (held.status() != 0 or buf[0] != 0u)
        {
            rc = -KOS_EIO;
        }
        cycles++;
        kos_sleep_for(kos_ms(1));
    }
    char const* word = "PASS";
    if (rc <= 0)
    {
        word = "FAIL";
    }
    char m[96];
    ksnprintf(m, sizeof(m), "[spishare] %s own bus, %u cycles, rc %d, longest %d us\n", word,
              static_cast<unsigned>(cycles), static_cast<int>(rc), static_cast<int>(longest / 1000));
    kos::print(m);
    eeprom.report();
    return 0;
}
