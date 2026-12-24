# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Drivers shared by the RP2040 and the RP2350. The directory is named for the pair
# rather than for a chip because the USB device and PL011 blocks are the same IP; a driver
# that is genuinely per-chip belongs under system/driver/<chip>/ like every other one.
add_subdirectory(rpusb)

# The console UART driver. An image holds one raw UART class definition, so no second UART
# driver may be linked beside it.
# LEVEL: UARTINTR is the OR of every enabled source (PL011 TRM DDI 0183G, 2.8.6). BAUD: a board may
# boot with no divisor to adopt, as QEMU virt does.
kickos_add_uart_console(pl011uart BACKEND ../pl011uart/uart_pl011.cc LINES irq:level BAUD 115200
                        UP "IRQ TX/RX" REGDIR arch/arm/chip/rp2xxx)
