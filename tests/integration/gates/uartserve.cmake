# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A UART served beside the console, over the emulator's second serial.

if(NOT TARGET uartserve)
  return()
endif()
kickos_add_qemu_test(TARGET uartserve SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_uartserve.sh"
  ARGS kernel)
kickos_add_qemu_test(TARGET uartserve_console SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_uartserve.sh"
  ARGS driver)
