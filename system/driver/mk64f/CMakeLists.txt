# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

kickos_add_class_engines(uart SOURCES uart_k64.cc CLASS kickos_class_mk64f REGDIR arch/arm/chip/mk64f)
add_subdirectory(k64dspi)
