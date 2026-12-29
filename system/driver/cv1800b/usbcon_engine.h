// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the usbcon program (system/service/usbcon) drives on this chip.

#ifndef KICKOS_SYSTEM_DRIVER_CV1800B_USBCON_ENGINE_H
#define KICKOS_SYSTEM_DRIVER_CV1800B_USBCON_ENGINE_H

#include "../dw_otg/dw_otg.h"

namespace kickos::usbcon
{
    constexpr char DEVICE[] = "/raw/usb0";
    using Controller = usb::dw::Otg;
    using Speed = usb::DualSpeed<Controller>;
    // Seven high-speed packets.
    constexpr uint32_t RX_SIZE = 4096u;
}

#endif
