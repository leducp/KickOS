# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A console driver that prints at its start, restarted, riding `conrestart`.

if(NOT TARGET conrestart)
  return()
endif()
add_test(NAME sim_console_restart
  COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_sim_conrestart.sh" "$<TARGET_FILE:conrestart>")
set_tests_properties(sim_console_restart PROPERTIES TIMEOUT 60)
