# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# teensy41-only apps. The directory IS the board gate (added only when KICKOS_BOARD is teensy41).

# Its driver crashes, and main judges it.
if(KICKOS_FAULT_ISOLATION)
  add_subdirectory(teensyeth)
endif()
