# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Several tasks sharing one served SPI bus, and what a transaction on it survives.

if(TARGET spishare)
  kickos_add_qemu_test(TARGET spishare SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_spishare.sh")
endif()
if(TARGET spihold AND KICKOS_ARCH STREQUAL "sim" AND KICKOS_MULTI_INSTANCE)
  kickos_inapplicable(spihold "the kernels of one process share one copy of each image")
elseif(TARGET spihold)
  set(_arms_judge "${PROJECT_SOURCE_DIR}/tests/integration/check_app_arms.sh")
  if(KICKOS_ARCH STREQUAL "sim")
    add_test(NAME sim_spihold COMMAND "${_arms_judge}" "$<TARGET_FILE:spihold>" spihold 119 "failed to start")
    kickos_boot_timeout(sim_spihold "${_arms_judge}")
  endif()
  kickos_add_qemu_test(TARGET spihold SCRIPT "${_arms_judge}" ARGS spihold 119 "failed to start")
endif()
