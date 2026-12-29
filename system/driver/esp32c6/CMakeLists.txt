# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

kickos_add_class_engines(uart SOURCES uart_c6.cc ../espuart/uart_esp.cc REGDIR arch/riscv/chip/esp32c6)
