# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# kickos_system: home of the fleet-wide system headers (the syscall error taxonomy,
# the frozen capability-index convention, and the init-service seam) plus the composed init.

# INTERFACE library: the header home. Propagated to every app because kickos_core
# links it (root CMakeLists.txt); it contributes no archive, so it must NOT sit in
# the RESCAN link group.
add_library(kickos_system INTERFACE)
target_include_directories(kickos_system INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")

# Chip-specific board/device drivers (kickos_uart, kickos_spi, ...): exported
# libs that build unprivileged but are system board support.
add_subdirectory(driver)

# The stock services a composition runs as programs, chip-agnostic.
add_subdirectory(service)

# A system target's init: the walk over the emitted
# table and kickos_init_entry. Objects rather than an archive, so the link always takes them. No
# image links it here: a system target carries it as KickOS::init.
add_library(kickos_init_compose OBJECT
  init/compose/entry.cc
  init/compose/walk.cc
  init/compose/message.cc)
kickos_apply_freestanding(kickos_init_compose)
target_link_libraries(kickos_init_compose PRIVATE kickos_user)
target_include_directories(kickos_init_compose PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
set_target_properties(kickos_init_compose PROPERTIES EXPORT_NAME init)
kickos_export_targets(kickos_init_compose)

# kickos_system is INTERFACE: no archive, exported for its headers.
kickos_export_targets(kickos_system)
