# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The CV1800B's doorbell (arch/riscv/chip/cv1800b/mailbox.h) and the start of its second core (second_core.h)
# over fake registers, which the MMIO accessors of ../drvbringup/seam reach. The headers are a node's: no
# other build's name the two blocks.
include("${PROJECT_SOURCE_DIR}/tests/unit/common/chip_headers.cmake")
kickos_chip_headers(cv1800b milkv-duo rv64imac _duo_include _duo_chip 0)
kickos_add_unit_test(NAME cv1800b_amp
  SOURCES amp.cc ${KICKOS_CHIP_HEADERS_milkv-duo}
  INCLUDES "${PROJECT_SOURCE_DIR}" "${_duo_chip}" "${PROJECT_SOURCE_DIR}/arch/riscv/common")
target_include_directories(cv1800b_amp BEFORE PRIVATE "${PROJECT_SOURCE_DIR}/tests/unit/drvbringup/seam")
# Ahead of the host build's own header of that name, whose guard it shares.
target_compile_options(cv1800b_amp PRIVATE "SHELL:-include \"${_duo_include}/kickos/chip_mmap.h\"")

# The lock of the two kernels (node_lock.h) over the words of an I2C controller's switch.
kickos_add_unit_test(NAME cv1800b_node_lock
  SOURCES node_lock.cc ${KICKOS_CHIP_HEADERS_milkv-duo}
  INCLUDES "${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/system/include")
target_include_directories(cv1800b_node_lock BEFORE PRIVATE "${PROJECT_SOURCE_DIR}/tests/unit/drvbringup/seam")
target_compile_options(cv1800b_node_lock PRIVATE "SHELL:-include \"${_duo_include}/kickos/chip_mmap.h\"")
