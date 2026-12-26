# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A create by a program's name, over a table of its own and a scripted trap.
kickos_add_unit_test(NAME task_create_by_name
  SOURCES by_name.cc "${PROJECT_SOURCE_DIR}/user/src/task_create.cc"
  KERNEL)
target_link_options(task_create_by_name PRIVATE "LINKER:--wrap=strlen")
