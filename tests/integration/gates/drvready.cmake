# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The packaged driver's readiness latch, riding `drvready`.

if(NOT TARGET drvready)
  return()
endif()
add_test(NAME sim_driver_ready
  COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_sim_drvready.sh" "$<TARGET_FILE:drvready>")
set_tests_properties(sim_driver_ready PROPERTIES TIMEOUT 60)
