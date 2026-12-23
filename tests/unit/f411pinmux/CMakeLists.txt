# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The STM32F411 pin word (arch/arm/chip/stm32f411/pinmux.h) over a fake register file.
kickos_add_unit_test(NAME f411pinmux
  SOURCES pinmux.cc
  INCLUDES "${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/system/include")
