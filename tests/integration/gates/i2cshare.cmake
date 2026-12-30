# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Two tasks sharing one served I2C bus, a device that holds it, and the deaths of its service.

if(TARGET i2cshare)
  set(_arms_judge "${PROJECT_SOURCE_DIR}/tests/integration/check_app_arms.sh")
  if(KICKOS_ARCH STREQUAL "sim")
    add_test(NAME sim_i2cshare COMMAND "${_arms_judge}" "$<TARGET_FILE:i2cshare>" i2cshare 25 "failed to start")
    kickos_boot_timeout(sim_i2cshare "${_arms_judge}")
  endif()
  kickos_add_qemu_test(TARGET i2cshare SCRIPT "${_arms_judge}" ARGS i2cshare 25 "failed to start")
endif()
