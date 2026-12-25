# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# LEVEL: the PLIC source stays asserted until the driver has drained the receiver and disarmed
# or fed the transmitter.
kickos_add_uart_console(ns16550irq BACKEND ../../ns16550/uart_ns16550.cc LINES irq:level
                        UP "IRQ TX/RX" REGDIR arch/riscv/chip/virt_rv64)
target_include_directories(kickos_ns16550irq PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../ns16550")
