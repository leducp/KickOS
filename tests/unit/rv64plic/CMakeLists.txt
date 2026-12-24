# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The QEMU RV64 `virt` chip's PLIC glue (arch/riscv/chip/virt_rv64/plic.h), the line functions
# its arch_rv_hw_* hooks forward to included, over a model PLIC that ignores a completion for a
# source its context has disabled and forwards again a source still asserted at its completion,
# as the specification states and QEMU's model does not, and looks for a pending source only where
# QEMU's does.
# drvbringup/seam is searched first: its MMIO accessors call the model.
kickos_add_unit_test(NAME rv64plic
  SOURCES plic.cc
  INCLUDES "${PROJECT_SOURCE_DIR}")
target_include_directories(rv64plic BEFORE PRIVATE
  "${PROJECT_SOURCE_DIR}/tests/unit/drvbringup/seam")
