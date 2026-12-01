# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The ports KOS_SYS_PINMUX_SET admits on the XMC4800 (arch/arm/chip/xmc4800/pinmux.h) and the
# STM32F411 (arch/arm/chip/stm32f411/pinmux.h).
kickos_add_unit_test(NAME pinmuxbound
  SOURCES ports.cc
  INCLUDES "${PROJECT_SOURCE_DIR}")
