# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Two pairs of tasks that use each other, one in each order of the file, and a task that uses itself.

if(NOT TARGET anyorder)
  return()
endif()
set(_arms_judge "${PROJECT_SOURCE_DIR}/tests/integration/check_app_arms.sh")
if(KICKOS_ARCH STREQUAL "sim")
  add_test(NAME sim_anyorder COMMAND "${_arms_judge}" "$<TARGET_FILE:anyorder>" anyorder 7 "failed to start")
  kickos_boot_timeout(sim_anyorder "${_arms_judge}")
else()
  kickos_add_qemu_test(TARGET anyorder SCRIPT "${_arms_judge}" ARGS anyorder 7 "failed to start")
endif()
