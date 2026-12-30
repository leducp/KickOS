# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The PMP entries that hold a node of an own-image AMP partition on RV64
# (arch/riscv/common/rv64_pmp.h), read through a model of the check the hart makes.
kickos_add_unit_test(NAME rv64pmp
  SOURCES pmp.cc
  INCLUDES "${PROJECT_SOURCE_DIR}")
