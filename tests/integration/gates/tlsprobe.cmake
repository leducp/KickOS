# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The thread-pointer arms riding `tlsprobe`.

if(NOT TARGET tlsprobe)
  return()
endif()
kickos_app_judge(tlsprobe tests/integration/check_qemu_tlsprobe.sh)
if(TARGET tlsprobe_wide)
  kickos_app_judge(tlsprobe_wide tests/integration/check_qemu_tlsprobe.sh
                   ARGS --image=tlsprobe_wide)
endif()

kickos_add_qemu_test(TARGET tlsprobe
  SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_qemu_tlsprobe.sh")

# Its two programs' mains in the merged ELF, where every image sits at an address of its own.
if(NOT KICKOS_IMAGE_EMBED)
  find_program(KICKOS_GDB NAMES gdb-multiarch)
  set(_tlsprobe_gdb gdb-multiarch)
  if(KICKOS_GDB)
    set(_tlsprobe_gdb "${KICKOS_GDB}")
  endif()
  kickos_add_qemu_test(NAME ${_tag}_gdb_main TARGET tlsprobe
    SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_gdb_space.sh"
    ARGS "${_tlsprobe_gdb}" "${CMAKE_NM}" "${PROJECT_SOURCE_DIR}")
endif()
