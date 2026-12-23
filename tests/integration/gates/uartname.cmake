# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A UART opened by its board name, and a line written through it to the emulator's second serial.

if(NOT TARGET uartname)
  return()
endif()
kickos_add_qemu_test(TARGET uartname SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_uartname.sh")
