# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The emulator's serial flash, read through the packaged PL022 service and by a task that drives the
# controller itself.

if(NOT TARGET spiflash)
  return()
endif()
kickos_add_qemu_test(TARGET spiflash SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_spiflash.sh"
  ARGS service "${CMAKE_NM}")
kickos_add_qemu_test(TARGET spiflash_own SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_spiflash.sh"
  ARGS own "${CMAKE_NM}")
