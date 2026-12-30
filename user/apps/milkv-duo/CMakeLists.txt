# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# milkv-duo-only apps. The directory IS the board gate (added only when KICKOS_BOARD is milkv-duo).

# Each is a whole system over the main core's devices.
if(KICKOS_AMP_NODE)
  return()
endif()
add_subdirectory(duoeth)
add_subdirectory(duoethrestart)
