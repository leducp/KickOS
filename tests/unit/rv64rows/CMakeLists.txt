# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Which device windows the locked PMP entries of an own-image AMP node on RV64 open
# (arch/riscv/rv64imac/node_rows.h), over the rows the entries are made from.
kickos_add_unit_test(NAME rv64rows
  SOURCES rows.cc
  INCLUDES "${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/user/include")
