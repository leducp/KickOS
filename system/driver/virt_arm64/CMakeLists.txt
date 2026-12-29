# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

kickos_add_class_engines(uart SOURCES ../pl011uart/uart_pl011.cc REGDIR arch/arm64/chip/virt_arm64)
