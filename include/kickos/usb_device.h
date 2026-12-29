// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_USB_DEVICE_H
#define KICKOS_USB_DEVICE_H

// Defined by every system target: 1 where a task of its composition may hold the chip's USB device
// controller, so chip init brings the USB clock tree up in that image and in no other.
#ifdef __cplusplus
extern "C" char const kickos_usb_device;
#else
extern char const kickos_usb_device;
#endif

#endif
