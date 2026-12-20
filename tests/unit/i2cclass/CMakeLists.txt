# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The refusals every backend of the I2C class <kickos/driver/i2c.h> shares, and that header
# compiled as C.
kickos_add_unit_test(NAME i2c_class
  SOURCES i2c_class.cc i2c_header.c
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include")
