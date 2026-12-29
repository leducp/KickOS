# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A client that waits on the served UART it watches, over a driver with no hardware.

if(NOT TARGET uartwatch)
  return()
endif()
if(KICKOS_ARCH STREQUAL "sim")
  add_test(NAME sim_uartwatch
    COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_uartwatch.sh" "$<TARGET_FILE:uartwatch>")
  set_tests_properties(sim_uartwatch PROPERTIES TIMEOUT 60)
else()
  kickos_add_qemu_test(TARGET uartwatch SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_uartwatch.sh")
endif()
