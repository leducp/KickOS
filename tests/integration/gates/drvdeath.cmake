# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The console-reclaim-on-driver-death arm, riding the three `drvdeath` images.

if(NOT TARGET drvdeath)
  return()
endif()
add_test(NAME sim_driver_death
  COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_sim_drvdeath.sh"
          "$<TARGET_FILE:drvdeath>" "$<TARGET_FILE:drvdeath_unserved>" "$<TARGET_FILE:drvdeath_held>")
set_tests_properties(sim_driver_death PROPERTIES TIMEOUT 120)
