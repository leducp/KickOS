# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A server a program writes signals the client that watches its path, riding `svcwatch`.

if(NOT TARGET svcwatch)
  return()
endif()
set(_arms_judge "${PROJECT_SOURCE_DIR}/tests/integration/check_app_arms.sh")
if(KICKOS_ARCH STREQUAL "sim")
  add_test(NAME sim_svcwatch COMMAND "${_arms_judge}" "$<TARGET_FILE:svcwatch>" svcwatch 8 "failed to start")
  kickos_boot_timeout(sim_svcwatch "${_arms_judge}")
endif()
kickos_add_qemu_test(TARGET svcwatch SCRIPT "${_arms_judge}" ARGS svcwatch 8 "failed to start")
