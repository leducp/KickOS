// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The PL022 SPI bus service (<kickos/driver/pl022spi.h>). The registers are spi_pl022.cc's and the
// protocol <kickos/sys/spi_service.h>'s. The class symbols it calls are renamed by CMakeLists.txt.

#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>

#include <kickos/driver/pl022spi.h>

#include <kickos/driver/declared/pl022spi.h>
#include <kickos/driver/spi.h>
#include <kickos/sys/driver_service.h>
#include <kickos/sys/spi_service.h>

#include <stdint.h>

namespace drv = kickos::driver;
namespace spi = kickos::spi;

namespace
{
    void bus_thread(void* arg)
    {
        auto const instance = static_cast<struct kos_driver_instance const*>(arg);

        struct kos_spi_bus_config cfg = {};
        cfg.irq = spi::KOS_SPI_CAP_LINE;
        cfg.notify = spi::KOS_SPI_CAP_NOTIFY;
        cfg.notify_bit = 0u; // where the bring-up attached line 0

        struct kos_spi_bus bus;
        int32_t const opened = kos_spi_bus_open_window(&bus, instance->window, instance->device, &cfg);
        if (opened < 0)
        {
            char line[64];
            ksnprintf(line, sizeof(line), "[pl022spi] ERROR: bus open rc %d\n", static_cast<int>(opened));
            kos::print(line);
            drv::trap();
        }

        kos::print("[pl022spi] SPI service up (IRQ-paced FIFO)\n");

        (void)spi::serve_loop(&bus);

        (void)kos_spi_bus_close(&bus);
        drv::trap();
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;
    static_assert(spi::desc_ok(k_desc), "the pl022spi cap positions do not match KOS_SPI_CAP_*");
    static_assert(KICKOS_DRIVER_SLOTS == KOS_BUS_DEV_MAX,
                  "the composition hands each client a mask of the slots serve_one keys");
}

extern "C"
{
    int pl022spi_start(struct kos_driver_start const* start)
    {
        return drv::bring_up<k_desc>(start);
    }
}
