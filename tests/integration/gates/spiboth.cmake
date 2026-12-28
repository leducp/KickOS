# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# One program on a bus of its own and on a served one, the emulator's flash on each in turn.

if(NOT TARGET spiboth)
  return()
endif()
kickos_add_qemu_test(TARGET spiboth SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_spiboth.sh"
  ARGS own)
kickos_add_qemu_test(TARGET spiboth_swap SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_spiboth.sh"
  ARGS served)
