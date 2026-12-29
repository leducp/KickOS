# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Raw frames to a program and back, over the network of the emulator, whose far end is a process of the test.

if(NOT TARGET ethecho)
  return()
endif()
kickos_add_qemu_test(TARGET ethecho SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_ethecho.sh")
if(TARGET ethrestart)
  kickos_add_qemu_test(TARGET ethrestart SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_ethecho.sh" ARGS crash)
endif()
