# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The MK64F pinmux refusal (arch/arm/chip/mk64f/pinmux.h): any PCR bit beside the function and
# the pad.
kickos_add_unit_test(NAME k64fpinmux
  SOURCES pinmux.cc
  INCLUDES "${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/system/include")
