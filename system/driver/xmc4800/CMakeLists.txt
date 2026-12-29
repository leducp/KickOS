# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

kickos_add_class_engines(uart SOURCES uart_usic.cc CLASS kickos_class_xmc4800 REGDIR arch/arm/chip/xmc4800)
add_subdirectory(xmcssc)
