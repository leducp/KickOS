# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# LEVEL: CPU interrupt 13 is level-triggered (TRM Table 8.3-2) and the UART latch stays set until
# the driver clears it.
kickos_add_uart_console(lx6uart BACKEND uart_lx6.cc ../../espuart/uart_esp.cc LINES irq:level
                        UP "IRQ TX/RX" REGDIR arch/xtensa/chip/esp32)
