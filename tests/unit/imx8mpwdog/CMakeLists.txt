# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The i.MX 8M Plus WDOGs (arch/arm64/chip/imx8mp/wdog.h): the ones the kernel disables the
# power-down counter of at boot, and the bases arch_periph_enable disables it on. imx8mp_mmap.h is
# forced ahead of every include: a host build generates no imx8mp chip header.
kickos_add_unit_test(NAME imx8mpwdog
  SOURCES wdog.cc
  INCLUDES "${PROJECT_SOURCE_DIR}")
target_compile_options(imx8mpwdog PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/imx8mp_mmap.h")
