# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A UART beside the console, served and driven by the program itself, over the emulator's second serial.

if(NOT TARGET uartserve)
  return()
endif()
kickos_add_qemu_test(TARGET uartserve SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_uartserve.sh"
  ARGS kernel service "${CMAKE_NM}")
kickos_add_qemu_test(TARGET uartserve_console SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_uartserve.sh"
  ARGS driver service "${CMAKE_NM}")
if(TARGET uartserve_own)
  kickos_add_qemu_test(TARGET uartserve_own SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_uartserve.sh"
    ARGS kernel own "${CMAKE_NM}")
endif()
