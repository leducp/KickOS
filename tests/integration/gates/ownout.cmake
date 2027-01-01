# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Tasks that print to a standard output of their own, none of it on the system's, riding `ownout`. Every line of
# a writer starts with `writer-<n>:`.

if(NOT TARGET ownout)
  return()
endif()
set(_arms_judge "${PROJECT_SOURCE_DIR}/tests/integration/check_app_arms.sh")
if(KICKOS_ARCH STREQUAL "sim")
  add_test(NAME sim_ownout COMMAND "${_arms_judge}" "$<TARGET_FILE:ownout>" ownout 9 "writer-.:" "failed to start")
  kickos_boot_timeout(sim_ownout "${_arms_judge}")
else()
  kickos_add_qemu_test(TARGET ownout SCRIPT "${_arms_judge}" ARGS ownout 9 "writer-.:" "failed to start")
endif()
