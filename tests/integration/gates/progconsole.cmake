# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The uart program and its clients' rights, riding `progconsole`: as the console over the emulator's serial
# port, and over a loopback UART of the sim.

if(NOT TARGET progconsole)
  return()
endif()
if(KICKOS_ARCH STREQUAL "sim")
  add_test(NAME sim_progconsole
    COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_progconsole.sh" "$<TARGET_FILE:progconsole>" loopback)
  set_tests_properties(sim_progconsole PROPERTIES TIMEOUT 60)
  return()
endif()
kickos_add_qemu_test(TARGET progconsole SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_progconsole.sh"
  ARGS typed)
kickos_add_qemu_test(TARGET progconsole_badname
  SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_progconsole_badname.sh")
