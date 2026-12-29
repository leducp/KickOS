# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

kickos_add_class_engines(uart SOURCES uart_sim.cc REGDIR arch/sim)
add_subdirectory(simcon)
