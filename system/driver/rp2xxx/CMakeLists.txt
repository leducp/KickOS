# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Drivers shared by the RP2040 and the RP2350. The directory is named for the pair
# rather than for a chip because the USB device and PL011 blocks are the same IP; a driver
# that is genuinely per-chip belongs under system/driver/<chip>/ like every other one.
# The controller of the usbcon program (system/service/usbcon): the folder of its usbcon_engine.h.
set_property(GLOBAL PROPERTY KICKOS_USBCON_ENGINE "${CMAKE_CURRENT_SOURCE_DIR}")
kickos_add_class_engines(uart SOURCES ../pl011uart/uart_pl011.cc REGDIR arch/arm/chip/rp2xxx)
