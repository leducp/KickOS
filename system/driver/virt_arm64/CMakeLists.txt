# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The console UART driver. An image holds one raw UART class definition, so no second UART
# driver may be linked beside it.
# LEVEL: UARTINTR is the OR of every enabled source (PL011 TRM DDI 0183G, 2.8.6). BAUD: a board may
# boot with no divisor to adopt, as QEMU virt does.
kickos_add_uart_console(pl011uart BACKEND ../pl011uart/uart_pl011.cc LINES irq:level BAUD 115200
                        UP "IRQ TX/RX" REGDIR arch/arm64/chip/virt_arm64)
