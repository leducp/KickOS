# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A console driver that never becomes ready, then one ready late.

if(NOT TARGET drvready)
  return()
endif()
if(KICKOS_ARCH STREQUAL "sim")
  add_test(NAME sim_drvready
    COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_drvready.sh" "$<TARGET_FILE:drvready>")
  set_tests_properties(sim_drvready PROPERTIES TIMEOUT 60)
else()
  kickos_add_qemu_test(TARGET drvready SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_drvready.sh")
endif()
