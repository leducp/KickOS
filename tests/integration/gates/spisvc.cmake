# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The SPI class over a bus a program serves, on a chip with no SPI engine or with one.

if(NOT TARGET spisvc)
  return()
endif()
kickos_add_qemu_test(TARGET spisvc
  SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_app_arms.sh"
  ARGS spisvc 8 "failed to start")
