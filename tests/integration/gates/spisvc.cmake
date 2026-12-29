# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The SPI class over a bus a program serves, on a chip with no SPI engine or with one.

if(NOT TARGET spisvc)
  return()
endif()
set(_arms_judge "${PROJECT_SOURCE_DIR}/tests/integration/check_app_arms.sh")
if(KICKOS_ARCH STREQUAL "sim")
  add_test(NAME sim_spisvc COMMAND "${_arms_judge}" "$<TARGET_FILE:spisvc>" spisvc 8 "failed to start")
  kickos_boot_timeout(sim_spisvc "${_arms_judge}")
endif()
kickos_add_qemu_test(TARGET spisvc SCRIPT "${_arms_judge}" ARGS spisvc 8 "failed to start")
