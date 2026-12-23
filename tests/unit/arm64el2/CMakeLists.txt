# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# What el2.cc computes (arch/arm64/common/el2_state.h): the register layouts under each value of
# HCR_EL2.E2H, and the registers that hand a trap back to EL1.
kickos_add_unit_test(NAME arm64el2
  SOURCES el2_state.cc
  INCLUDES "${PROJECT_SOURCE_DIR}")
