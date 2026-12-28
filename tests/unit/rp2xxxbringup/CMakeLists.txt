# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The values both RP2xxx parts' bring-up computes: the system timer's tick divisor and a pin
# function's pad side.
kickos_add_unit_test(NAME rp2xxx_bringup
  SOURCES bringup_values.cc
  INCLUDES "${PROJECT_SOURCE_DIR}")

# Each part's own table of the blocks a task may hold, against its datasheet's bases and bits.
foreach(_part "rp2040 picopi armv6m" "rp2350 pizero2350 armv7m")
  separate_arguments(_part)
  list(POP_FRONT _part _chip _board _arch)
  kickos_chip_headers(${_chip} ${_board} ${_arch} _include _generated)
  kickos_add_unit_test(NAME ${_chip}_grants
    SOURCES grants.cc ${KICKOS_CHIP_HEADERS_${_board}}
    INCLUDES "${PROJECT_SOURCE_DIR}/arch/arm/chip/${_chip}")
  target_include_directories(${_chip}_grants BEFORE PRIVATE "${_include}")
  string(TOUPPER ${_chip} _name)
  target_compile_definitions(${_chip}_grants PRIVATE PART_${_name}=1)
endforeach()
