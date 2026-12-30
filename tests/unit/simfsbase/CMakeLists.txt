# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

kickos_add_unit_test(NAME sim_fs_base SOURCES fs_base.cc
  INCLUDES "${PROJECT_SOURCE_DIR}/arch/sim")
