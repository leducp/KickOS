# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A console driver that prints at its start, restarted, then gone for good, riding `conrestart`.

if(NOT TARGET conrestart)
  return()
endif()
if(KICKOS_ARCH STREQUAL "sim")
  add_test(NAME sim_conrestart
    COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_conrestart.sh" "$<TARGET_FILE:conrestart>")
  set_tests_properties(sim_conrestart PROPERTIES TIMEOUT 60)
else()
  kickos_add_qemu_test(TARGET conrestart SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_conrestart.sh")
endif()
