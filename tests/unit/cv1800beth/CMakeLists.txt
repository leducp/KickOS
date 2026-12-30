# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The clock and the resets of the CV1800B's Ethernet MAC and PHY (arch/riscv/chip/cv1800b/eth_gate.h) over a
# fake CLKGEN and RSTGEN and a fake PHY, which the MMIO accessors of ../drvbringup/seam reach.
include("${PROJECT_SOURCE_DIR}/tests/unit/common/chip_headers.cmake")
kickos_chip_headers(cv1800b milkv-duo rv64imac _duo_include _duo_generated)
kickos_add_unit_test(NAME cv1800b_eth_gate
  SOURCES eth_gate.cc ${KICKOS_CHIP_HEADERS_milkv-duo}
  INCLUDES "${PROJECT_SOURCE_DIR}")
target_include_directories(cv1800b_eth_gate BEFORE PRIVATE "${PROJECT_SOURCE_DIR}/tests/unit/drvbringup/seam")
# Ahead of the host build's own header of that name, whose guard it shares.
target_compile_options(cv1800b_eth_gate PRIVATE "SHELL:-include \"${_duo_include}/kickos/chip_mmap.h\"")
