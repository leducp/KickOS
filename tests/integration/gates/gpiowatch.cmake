# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A task waiting on the pins of an emulated controller.

if(NOT TARGET gpiowatch)
  return()
endif()
kickos_add_qemu_test(TARGET gpiowatch
  SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_gpiowatch.sh")
