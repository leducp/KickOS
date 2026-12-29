# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# frdmk64f-only apps. The directory IS the board gate (added only when KICKOS_BOARD is
# frdmk64f).

add_subdirectory(k64drv)
add_subdirectory(k64eth)

# It #errors without enforcement.
if(KICKOS_HAVE_MPU)
  add_subdirectory(k64dspi)
endif()
