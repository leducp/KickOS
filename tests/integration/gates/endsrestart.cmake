# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The task `ends` names faults twice, is started again each time, then returns 0. The exit status is the
# verdict.

if(NOT TARGET endsrestart)
  return()
endif()
add_test(NAME sim_ends_restart COMMAND "$<TARGET_FILE:endsrestart>")
set_tests_properties(sim_ends_restart PROPERTIES TIMEOUT 60)
