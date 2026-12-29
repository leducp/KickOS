# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A program as the console of its system, over the emulator's serial port, riding `progconsole`.

if(NOT TARGET progconsole)
  return()
endif()
kickos_add_qemu_test(TARGET progconsole SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_progconsole.sh")
kickos_add_qemu_test(TARGET progconsole_badname
  SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_progconsole_badname.sh")
