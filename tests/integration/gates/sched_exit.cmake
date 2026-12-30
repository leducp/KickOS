# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Several boards in one run of the sim, whose payload is `sched_exit`, with the kernel's console and
# with a program's, then `cxxtest`.

if(NOT TARGET sched_exit)
  return()
endif()
if(NOT TARGET cxxtest)
  kickos_unbooted(sched_exit "sim_boards boots it on the sim's base preset")
  kickos_unbooted(sched_exit_served "sim_boards boots it on the sim's base preset")
  return()
endif()
add_test(NAME sim_boards
  COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_sim_boards.sh"
          "$<TARGET_FILE:sched_exit>" "$<TARGET_FILE:sched_exit_served>" "$<TARGET_FILE:cxxtest>"
          "$<TARGET_FILE:libc_exit>" "$<TARGET_FILE:simrun>"
          "$<TARGET_FILE:simrun_badwrite>")
set_tests_properties(sim_boards PROPERTIES TIMEOUT 300)
