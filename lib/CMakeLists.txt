# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# strerror.cc carries prose no other member needs, so it is its own member: an image
# that never names an error code leaves it unextracted, as rtt.cc.obj already is.
add_library(kickos_lib STATIC
  libc/fmt.cc
  strerror.cc
  rtt.cc)
kickos_apply_freestanding(kickos_lib)
# errno.h / strerror.h live in the kickos_system header home.
target_include_directories(kickos_lib PRIVATE "${PROJECT_SOURCE_DIR}/system/include")

# Only where the kernel calls these under the app's names (kickos/kruntime.h), on the sim for its
# programs, whose kernel takes the PC's, and on M-profile
# Arm the run-time ABI's divide-by-zero hooks. Objects, never archive members: beside the libc's
# and libgcc's archives, the link order would choose the copy.
# kickos_string_scan holds the same objects for the gates that read archives.
if(NOT KICKOS_HAVE_ASPACE)
  add_library(kickos_string OBJECT libc/string.cc)
  if(KICKOS_ARCH MATCHES "^armv[67]m$")
    target_sources(kickos_string PRIVATE "${PROJECT_SOURCE_DIR}/arch/arm/common/aeabi_div0.cc")
  endif()
  kickos_apply_freestanding(kickos_string)
  target_include_directories(kickos_string PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  # The word loops in string.cc are the memcpy/memset idiom, and the pass that rewrites
  # that idiom into a library call would turn each of them into a call to itself.
  set_source_files_properties(libc/string.cc PROPERTIES
    COMPILE_OPTIONS "-fno-tree-loop-distribute-patterns")
  add_library(kickos_string_scan STATIC $<TARGET_OBJECTS:kickos_string>)
  kickos_export_targets(kickos_string)
endif()

# The same functions for the programs alone: the RISC-V newlib copies and fills one byte at a time. Those of the
# other translating architectures do better than string.cc, and stay.
if(KICKOS_HAVE_ASPACE AND KICKOS_ARCH STREQUAL "rv64imac")
  add_library(kickos_string_user OBJECT libc/string.cc)
  kickos_apply_freestanding(kickos_string_user)
  target_include_directories(kickos_string_user PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  set_source_files_properties(libc/string.cc PROPERTIES
    COMPILE_OPTIONS "-fno-tree-loop-distribute-patterns")
  kickos_export_targets(kickos_string_user)
endif()

target_include_directories(kickos_lib PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
kickos_export_targets(kickos_lib)
