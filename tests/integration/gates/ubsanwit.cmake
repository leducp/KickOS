# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Undefined behaviour in a program of a UBSan build, riding `ubsanwit`.

if(NOT TARGET ubsanwit)
  return()
endif()
add_test(NAME sim_ubsanwit
  COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_ubsanwit.sh" "$<TARGET_FILE:ubsanwit>"
          "${KICKOS_TOOLCHAIN_BIN_x86_64-elf}/x86_64-elf-addr2line")
kickos_boot_timeout(sim_ubsanwit "${PROJECT_SOURCE_DIR}/tests/integration/check_ubsanwit.sh")
