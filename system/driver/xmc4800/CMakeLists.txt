# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

kickos_add_class_engines(uart SOURCES uart_usic.cc REGDIR arch/arm/chip/xmc4800)
kickos_add_class_engines(spi SOURCES spi_usic.cc REGDIR arch/arm/chip/xmc4800)
