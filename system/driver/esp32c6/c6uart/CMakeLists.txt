# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# LEVEL: the UART source stays asserted until the driver clears the latch.
kickos_add_uart_console(c6uart BACKEND uart_c6.cc ../../espuart/uart_esp.cc LINES irq:level
                        UP "IRQ TX/RX" REGDIR arch/riscv/chip/esp32c6)
