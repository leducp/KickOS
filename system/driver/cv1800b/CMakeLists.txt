# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

kickos_add_class_engines(uart SOURCES ../ns16550/uart_ns16550.cc REGDIR arch/riscv/chip/cv1800b)
add_subdirectory(i2c)
add_subdirectory(dwusb)
