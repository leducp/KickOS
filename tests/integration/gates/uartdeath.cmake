# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The uart program killed after it has served and restarted, as the console and over a loopback UART.

if(NOT TARGET uartdeath)
  return()
endif()
if(NOT KICKOS_ARCH STREQUAL "sim")
  kickos_add_qemu_test(TARGET uartdeath SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_uartdeath.sh")
  return()
endif()
add_test(NAME sim_uartdeath
  COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_uartdeath.sh" "$<TARGET_FILE:uartdeath>")
add_test(NAME sim_uartdeath_watch
  COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_uartwatch.sh" "$<TARGET_FILE:uartdeath_watch>")
set_tests_properties(sim_uartdeath sim_uartdeath_watch PROPERTIES TIMEOUT 60)
