# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A restart of image 1 starts from the image's data, riding `restartwit`.

if(NOT TARGET restartwit)
  return()
endif()
if(KICKOS_ARCH STREQUAL "sim" AND KICKOS_MULTI_INSTANCE)
  kickos_inapplicable(restartwit "the kernels of one process share one copy of each image")
  return()
endif()
kickos_app_judge(restartwit tests/integration/check_restartwit.sh)
set(_restartwit_judge "${PROJECT_SOURCE_DIR}/tests/integration/check_restartwit.sh")
if(KICKOS_ARCH STREQUAL "sim")
  add_test(NAME sim_restartwit COMMAND "${_restartwit_judge}" "$<TARGET_FILE:restartwit>")
  kickos_boot_timeout(sim_restartwit "${_restartwit_judge}")
endif()
kickos_add_qemu_test(TARGET restartwit SCRIPT "${_restartwit_judge}")
