# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The GPIO class on an emulated controller: the pins of /dev/gpio0 written and read back.

if(NOT TARGET gpioblink)
  return()
endif()
kickos_add_qemu_test(TARGET gpioblink
  SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_gpioblink.sh")
