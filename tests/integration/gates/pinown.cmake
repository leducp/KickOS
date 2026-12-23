# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A task's pins are its own, its restart's again, and its own again after a loan, riding `pinown`.

if(NOT TARGET pinown)
  return()
endif()
kickos_add_qemu_test(TARGET pinown
  SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_app_arms.sh"
  ARGS pinown 13 "failed to start")
