# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

kickos_add_unit_test(NAME sim_host_stack SOURCES host_stack.cc
  INCLUDES "${PROJECT_SOURCE_DIR}/arch/sim")
