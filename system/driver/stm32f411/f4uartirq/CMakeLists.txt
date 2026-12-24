# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# LEVEL: every USART event is ORed into one request line (RM0383 sec.19.4 Figure 191), so a
# status flag stays asserted until the driver clears it at the peripheral. ORE is the one that
# matters: RXNEIE arms it, and a bare DR read does not clear it.
kickos_add_uart_console(f4uartirq BACKEND ../uart_stm32f4.cc LINES global:level BAUD 115200
                        UP "IRQ TX/RX" REGDIR arch/arm/chip/stm32f411 CLASS kickos_class_stm32f411)
