// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The DW_apb_ssi SPI bus service (<kickos/driver/dwssi.h>). The registers are spi_dw_ssi.cc's and the
// protocol <kickos/sys/spi_service.h>'s.

#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>

#include <kickos/driver/dwssi.h>

#include <kickos/driver/declared/dwssi.h>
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
            ksnprintf(line, sizeof(line), "[dwssi] ERROR: bus open rc %d\n", static_cast<int>(opened));
            kos::print(line);
            drv::trap();
        }

        kos::print("[dwssi] SPI service up (IRQ-paced FIFO)\n");

        (void)spi::serve_loop(&bus);

        (void)kos_spi_bus_close(&bus);
        drv::trap();
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;
    static_assert(spi::desc_ok(k_desc), "the dwssi cap positions do not match KOS_SPI_CAP_*");
}

extern "C"
{
    int dwssi_start(struct kos_driver_start const* start)
    {
        return drv::bring_up<k_desc>(start);
    }
}
