# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

kickos_add_unit_test(NAME byte_ring
  SOURCES byte_ring.cc
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")

# What every console service takes from user/src/console_ring.cc.
kickos_add_unit_test(NAME console_write
  SOURCES console_write.cc "${PROJECT_SOURCE_DIR}/user/src/console_ring.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
