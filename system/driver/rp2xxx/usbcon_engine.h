// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the usbcon program (system/service/usbcon) drives on this chip.

#ifndef KICKOS_SYSTEM_DRIVER_RP2XXX_USBCON_ENGINE_H
#define KICKOS_SYSTEM_DRIVER_RP2XXX_USBCON_ENGINE_H

#include "rp_usb_dev.h"

namespace kickos::usbcon
{
    constexpr char DEVICE[] = "/raw/usbctrl";
    using Controller = rpusb::RpUsb;
    using Speed = usb::FullSpeed<Controller>;
    constexpr uint32_t RX_SIZE = 512u;
}

#endif
