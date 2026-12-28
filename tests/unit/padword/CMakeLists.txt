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

# The CV1800B's word has a row for each pin its chip file names, so its test reads the generated headers.
include("${PROJECT_SOURCE_DIR}/tests/unit/common/chip_headers.cmake")
kickos_chip_headers(cv1800b milkv-duo rv64imac _cv_include _cv_generated)
kickos_add_unit_test(NAME padword_cv1800b
  SOURCES cv1800b.cc ${KICKOS_CHIP_HEADERS_milkv-duo}
  INCLUDES "${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/system/include")
# Ahead of the host build's own headers of those names, whose guards they share.
target_compile_options(padword_cv1800b PRIVATE "SHELL:-include \"${_cv_include}/kickos/chip_limits.h\""
                       "SHELL:-include \"${_cv_include}/kickos/chip_mmap.h\"")
