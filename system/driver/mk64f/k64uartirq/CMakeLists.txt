# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# LEVEL: every source on both vectors is a status flag that stays asserted until the driver
# clears it at the peripheral. err carries S1.OR, which can stay set with RDRF clear and then
# raises nothing on rxtx (../uart_k64.cc).
kickos_add_uart_console(k64uartirq BACKEND ../uart_k64.cc LINES rxtx:level err:level BAUD 115200
                        UP "IRQ TX/RX" REGDIR arch/arm/chip/mk64f CLASS kickos_class_mk64f)
