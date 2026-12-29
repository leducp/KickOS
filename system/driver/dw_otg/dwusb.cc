// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The USB CDC-ACM console driver over the Synopsys OTG core (dw_otg.h), on
// <kickos/sys/usb_cdc_service.h>.

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <kickos/driver/declared/dwusb.h>
#include <kickos/driver/window.h>
#include <kickos/sys/driver_service.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/usb_cdc_service.h>

#include "dw_otg.h"

#include <stddef.h>
#include <stdint.h>

namespace drv = kickos::driver;
namespace usb = kickos::usb;

namespace
{
    using Otg = usb::dw::Otg;

    // The class's own receive ring does not hold one high-speed packet. This one holds seven.
    constexpr uint32_t RX_RING = 4096u;

    // The class's share first, where its latch offset and its service thread expect it.
    struct Block
    {
        usb::Shared sh;
        usb::dw::Packets packets;
        uint32_t window;
        uint8_t rx[RX_RING];
    };

    static_assert(offsetof(Block, sh) == 0u and sizeof(Block) <= KICKOS_DRIVER_BLOCK_SIZE,
                  "the dwusb block is the class's share, the packets and the receive ring, in one grant");

    char const* reason(int rc)
    {
        if (rc == -KOS_ETIMEDOUT)
        {
            return ": the core stays in host mode\n";
        }
        if (rc == -KOS_EIO)
        {
            return ": the core does not end its reset, or does not leave it\n";
        }
        return ": its clock and reset are refused\n";
    }

    void dwusb_irq_thread(void* arg)
    {
        Block* const blk = static_cast<Block*>(arg);
        uintptr_t const regs = kos_device_window_regs(blk->window);
        if (regs == 0u)
        {
            drv::trap();
        }
        Otg dev(regs, blk->window, &blk->packets, &blk->sh);
        usb::Cdc<Otg, usb::DualSpeed<Otg>> cdc(dev, &blk->sh);
        int const rc = cdc.bring_up();
        if (rc != 0)
        {
            // Leaving the ready latch clear ends the task: the service thread's wait expires.
            drv::report("dwusb");
            drv::report(reason(rc));
            drv::trap();
        }
        usb::irq_loop(cdc, &blk->sh); // never returns
    }

    void dwusb_service_thread(void* arg)
    {
        usb::console_serve_loop(&static_cast<Block*>(arg)->sh);
    }

    int block_init(void* raw, struct kos_driver_instance const* instance)
    {
        Block* const blk = static_cast<Block*>(raw);
        blk->window = instance->window;
        usb::shared_init(&blk->sh);
        kos_byte_ring_init(&blk->sh.rx, blk->rx, sizeof(blk->rx));
        kickos::console::events_init(&blk->sh.events, instance);
        return 0;
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;
    static_assert(drv::ring_doorbell_shape_ok(k_desc, usb::KOS_USB_READY_OFFSET, KICKOS_DRIVER_BLOCK_SIZE),
                  "the dwusb cap positions do not match KOS_USB_CAP_*");
}

extern "C"
{

int dwusb_console_start(struct kos_driver_start const* start)
{
    return drv::bring_up<k_desc>(start);
}

}
