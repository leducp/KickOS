// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// K64F/DSPI0 SPI bus SERVICE (see <kickos/driver/k64dspi.h>). This file owns NO register: the
// silicon is spi_dspi.cc and the wire choreography is <kickos/sys/spi_service.h>.
//
// THE SERVICE'S CLASS INSTANCE IS PRIVATE TO THIS LIBRARY: its five class symbols are renamed
// by the target's own compile definitions (CMakeLists.txt beside this file), because an image
// hosting this service may also hold a consumer that reached the public names through the
// proxy. A SIXTH call that forgets its rename is reported as a duplicate symbol ONLY where
// another definer of that public name (the proxy, a mock) is in the same link:
// spi_dspi.cc.o is extracted here by its renamed five regardless, so the missed name enters
// the link as a definition. Forgetting the rename on ALL FIVE is not reported at all; see the
// shadowing warning in <kickos/driver/spi.h>.

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <kickos/driver/k64dspi.h>

#include <kickos/driver/declared/k64dspi.h>
#include <kickos/driver/spi.h>
#include <kickos/sys/driver_service.h>
#include <kickos/sys/spi_service.h>

#include <stdint.h>

namespace drv = kickos::driver;
namespace spi = kickos::spi;

namespace
{
    // UNPRIVILEGED driver thread.
    void bus_thread(void* arg)
    {
        auto const instance = static_cast<struct kos_driver_instance const*>(arg);

        struct kos_spi_bus_config cfg;
        cfg.irq = KOS_CAP_NONE; // the DSPI pump polls its FIFOs
        cfg.notify = KOS_CAP_NONE; // and so blocks on nothing
        cfg.notify_bit = 0;
        cfg.irq_index = 0u;

        struct kos_spi_bus bus;
        int32_t const opened = kos_spi_bus_open_window(&bus, instance->window, instance->device, &cfg);
        if (opened < 0)
        {
            kos::print("[k64dspi] ERROR: bus bring-up refused, DSPI0 unreachable\n");
            drv::trap();
        }

        kos::print("[k64dspi] SPI service up (DSPI0, polled FIFO, GPIO CS)\n");

        (void)spi::serve_loop(&bus);

        (void)kos_spi_bus_close(&bus);
        drv::trap();
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;

    static_assert(drv::valid(k_desc), "the k64dspi descriptor is not a well-formed driver shape");
    static_assert(spi::desc_ok(k_desc), "the k64dspi cap positions do not match KOS_SPI_CAP_*");
    static_assert(KICKOS_DRIVER_SLOTS == KOS_BUS_DEV_MAX,
                  "the composition hands each client a mask of the slots serve_one keys");
}

extern "C"
{
    int k64dspi_spi_start(struct kos_driver_instance* instance)
    {
        int32_t const muxed = k64dspi_bus_mux(instance->device);
        if (muxed != 0)
        {
            kos::print("[k64dspi] ERROR: the board device over the DSPI window was not muxed\n");
            return muxed;
        }
        return drv::bring_up(k_desc, instance);
    }
}
