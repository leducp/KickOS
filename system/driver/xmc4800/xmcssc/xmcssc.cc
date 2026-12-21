// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// XMC4800/USIC0-CH1 SSC (SPI) bus SERVICE (see <kickos/driver/xmcssc.h>). This file owns NO
// register: the silicon is spi_usic.cc and the wire choreography is <kickos/sys/spi_service.h>.
//
// THE SERVICE'S CLASS INSTANCE IS PRIVATE TO THIS LIBRARY: its five class symbols are renamed
// by the target's own compile definitions (CMakeLists.txt beside this file), because an image
// hosting this service may also hold a consumer that reached the public names through the
// proxy. A SIXTH call that forgets its rename is reported as a duplicate symbol ONLY where
// another definer of that public name (the proxy, a mock) is in the same link:
// spi_usic.cc.o is extracted here by its renamed five regardless, so the missed name enters
// the link as a definition. Forgetting the rename on ALL FIVE is not reported at all; see the
// shadowing warning in <kickos/driver/spi.h>.

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <kickos/driver/xmcssc.h>

#include <kickos/driver/declared/xmcssc.h>
#include <kickos/driver/spi.h>
#include <kickos/sys/driver_service.h>
#include <kickos/sys/spi_service.h>
#include <kickos/sys/table.h> // KOS_TABLE_NONE

#include <stdint.h>

namespace drv = kickos::driver;
namespace spi = kickos::spi;

namespace
{
    // UNPRIVILEGED driver thread, on the U0C1 window the driver's DEVICE pins. USIC0's module clock
    // and reset are released here, or by the kernel's console bring-up where the console is USIC0's.
    void bus_thread(void* arg)
    {
        // The line is already owned before the bus open arms RIEN/AIEN, which is the ordering
        // the first receive event needs.
        auto const instance = static_cast<struct kos_driver_instance const*>(arg);
        struct kos_spi_bus_config cfg;
        cfg.irq_index = instance->lines[0].index;
        cfg.irq = spi::KOS_SPI_CAP_LINE;
        // The bring-up attached LINE 0 to this object on BIT 0 and handed the unbadged
        // capability here: this thread binds it and waits on that bit.
        cfg.notify = spi::KOS_SPI_CAP_NOTIFY;
        cfg.notify_bit = 0;

        (void)kos_periph_enable(instance->window);
        struct kos_spi_bus bus;
        int32_t const opened = kos_spi_bus_open_window(&bus, instance->window, instance->device, &cfg);
        if (opened < 0)
        {
            kos::print("[xmcssc] ERROR: channel bring-up refused (a PV register store was "
                         "discarded)\n");
            drv::trap();
        }

        kos::print("[xmcssc] SPI service up (USIC0-CH1 SSC, IRQ-paced, HW CS on SELO0)\n");

        (void)spi::serve_loop(&bus);

        (void)kos_spi_bus_close(&bus);
        drv::trap();
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;

    static_assert(drv::valid(k_desc), "the xmcssc descriptor is not a well-formed driver shape");
    static_assert(spi::desc_ok(k_desc), "the xmcssc cap positions do not match KOS_SPI_CAP_*");
    static_assert(KICKOS_DRIVER_SLOTS == KOS_BUS_DEV_MAX,
                  "the composition hands each client a mask of the slots serve_one keys");
}

extern "C"
{
    int xmc_spi0_start(struct kos_driver_instance* instance)
    {
        if (instance->window == KOS_TABLE_NONE)
        {
            kos::print("[xmcssc] ERROR: the instance holds no register window\n");
            return -KOS_EBADF;
        }
        return drv::bring_up(k_desc, instance);
    }
}
