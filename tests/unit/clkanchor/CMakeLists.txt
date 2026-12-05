# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The tick-to-ns anchor of every chip whose arch_clock_now converts a hardware tick count
# (arch/include/kickos/arch/clk_q32.h, clk_anchor.h), over the headers as they ship.
kickos_add_unit_test(NAME clk_anchor
  SOURCES clk_anchor.cc
  INCLUDES "${PROJECT_SOURCE_DIR}/arch/include" "${PROJECT_SOURCE_DIR}/include")
