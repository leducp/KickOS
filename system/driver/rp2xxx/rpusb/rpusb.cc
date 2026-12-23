// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RP2040 / RP2350 USB CDC-ACM console driver on <kickos/sys/usb_cdc_service.h>. One backend
// for both chips; the controller itself is rp_usb_dev.h.
//
// Register facts come from the RP2350 datasheet section 12.7 and the RP2040 datasheet
// section 4.1 via rp_usb_regs.h.

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <kickos/driver/declared/rpusb.h>
#include <kickos/driver/window.h>
#include <kickos/sys/driver_service.h>
#include <kickos/sys/usb_cdc_service.h>

#include "rp_usb_dev.h"
#include "rp_usb_regs.h"

#include <stddef.h>
#include <stdint.h>

namespace drv = kickos::driver;
namespace reg = kickos::rpusb::reg;
namespace usb = kickos::usb;

namespace
{
    // The ring block: the class's share first, where its latch offset and its service thread
    // expect it.
    struct Block
    {
        usb::Shared sh;
        uint16_t window;
    };

    static_assert(offsetof(Block, sh) == 0u and sizeof(Block) <= usb::KOS_USB_BLOCK_SIZE,
                  "the rpusb block is the class's share and the window's place, in one grant");

    void rpusb_irq_thread(void* arg)
    {
        Block* const blk = static_cast<Block*>(arg);
        usb::Shared* sh = &blk->sh;
        kickos::rpusb::RpUsb dev;
        dev.sh = sh;
        // One window: the DPRAM, and the register block above it.
        dev.dpram = kos_device_window_regs(blk->window);
        if (dev.dpram == 0u)
        {
            drv::trap();
        }
        dev.regs = dev.dpram + (reg::REGS_BASE - reg::DPRAM_BASE);
        usb::Cdc<kickos::rpusb::RpUsb> cdc(dev, sh);
        if (cdc.bring_up() != 0)
        {
            // Leaving the ready latch clear is the report.
            drv::trap();
        }
        usb::irq_loop(cdc, sh); // never returns
    }

    void rpusb_service_thread(void* arg)
    {
        usb::console_serve_loop(static_cast<usb::Shared*>(arg));
    }

    int block_init(void* raw, struct kos_driver_instance const* instance)
    {
        Block* const blk = static_cast<Block*>(raw);
        blk->window = instance->window;
        usb::shared_init(&blk->sh);
        return 0;
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;

    static_assert(drv::valid(k_desc), "the rpusb descriptor is not a well-formed driver shape");
    static_assert(usb::desc_ok(k_desc), "the rpusb cap positions do not match KOS_USB_CAP_*");
}

extern "C"
{

int rpusb_console_start(struct kos_driver_start const* start)
{
    return drv::bring_up(k_desc, start);
}

}
