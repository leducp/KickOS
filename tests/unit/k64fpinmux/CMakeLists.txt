# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The MK64F pinmux refusal (arch/arm/chip/mk64f/pinmux.h): a PCR lock on the pin the kernel takes
# back at the terminal panic.
kickos_add_unit_test(NAME k64fpinmux
  SOURCES pinmux.cc
  INCLUDES "${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/system/include")
