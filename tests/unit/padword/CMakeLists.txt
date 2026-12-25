# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# What the pin word of each chip below writes of its pad (arch/.../chip/<chip>/pinmux.h) over a fake
# register file. Each source states the few generated values its chip's headers read: a host build
# generates no header of theirs.
foreach(_chip rx72m xmc4800 sam3x8e esp32 esp32c6 rp2xxx)
  kickos_add_unit_test(NAME padword_${_chip}
    SOURCES ${_chip}.cc
    INCLUDES "${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/system/include" "${PROJECT_SOURCE_DIR}/arch/common")
endforeach()
