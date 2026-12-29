// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the usbcon program (system/service/usbcon) drives on this chip.

#ifndef KICKOS_SYSTEM_DRIVER_IMXRT1062_USBCON_ENGINE_H
#define KICKOS_SYSTEM_DRIVER_IMXRT1062_USBCON_ENGINE_H

#include "rt_usb_dev.h"

namespace kickos::usbcon
{
    constexpr char DEVICE[] = "/raw/usb1";
    using Controller = rtusb::RtUsb;
    using Speed = usb::FullSpeed<Controller>;
    constexpr uint32_t RX_SIZE = 512u;
}

#endif
