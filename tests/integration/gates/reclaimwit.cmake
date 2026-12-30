# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The console-reclaim gates, one per mode, riding `reclaimwit`, `reclaimwit_drain` and `reclaimwit_init`.

if(NOT TARGET reclaimwit)
  return()
endif()
kickos_app_judge(reclaimwit tests/integration/check_reclaimwit.sh ARGS park)
kickos_app_judge(reclaimwit_drain tests/integration/check_reclaimwit.sh ARGS drain)

set(_reclaimwit_script "${PROJECT_SOURCE_DIR}/tests/integration/check_reclaimwit.sh")

if(KICKOS_ARCH STREQUAL "sim")
  add_test(NAME sim_reclaimwit_park
    COMMAND "${_reclaimwit_script}" "$<TARGET_FILE:reclaimwit>" park)
  add_test(NAME sim_reclaimwit_drain
    COMMAND "${_reclaimwit_script}" "$<TARGET_FILE:reclaimwit_drain>" drain)
  set_tests_properties(sim_reclaimwit_park sim_reclaimwit_drain PROPERTIES TIMEOUT 120)
else()
  kickos_add_qemu_test(NAME ${_tag}_reclaimwit_park TARGET reclaimwit
    SCRIPT "${_reclaimwit_script}" ARGS park)
  kickos_add_qemu_test(NAME ${_tag}_reclaimwit_drain TARGET reclaimwit_drain
    SCRIPT "${_reclaimwit_script}" ARGS drain)
endif()
if(TARGET reclaimwit_init)
  kickos_app_judge(reclaimwit_init tests/integration/check_reclaimwit.sh ARGS init)
  if(KICKOS_ARCH STREQUAL "sim")
    kickos_add_boot_test(TARGET reclaimwit_init SCRIPT "${_reclaimwit_script}" ARGS init)
  else()
    kickos_add_qemu_test(NAME ${_tag}_reclaimwit_init TARGET reclaimwit_init
      SCRIPT "${_reclaimwit_script}" ARGS init)
  endif()
endif()
