# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Toolchain for the KickOS sim, which runs in a process of an x86-64 Linux PC. Its programs are a
# board's: the KickOS toolchain's x86_64-elf family builds them, with its newlib and libstdc++. The
# kernel, arch/sim and the final link take this PC's own compiler, which cmake/host_compiler.cmake
# finds.

set(CMAKE_SYSTEM_NAME      Generic)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

if(NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL "x86_64")
  message(FATAL_ERROR "KickOS: the sim runs on an x86-64 Linux PC, and this one is "
    "${CMAKE_HOST_SYSTEM_NAME} on ${CMAKE_HOST_SYSTEM_PROCESSOR}")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/toolchain-common.cmake")

set(KICKOS_TOOLCHAIN_DEFAULT_BOARD "sim")
set(KICKOS_BOARD "${KICKOS_TOOLCHAIN_DEFAULT_BOARD}" CACHE STRING "Target board: sim")

kickos_toolchain_board_descriptor("sim")
kickos_toolchain_export_baseline("")

kickos_toolchain_package(x86_64-elf)
set(KICKOS_SIM_TOOLCHAIN TRUE)
find_program(CMAKE_OBJDUMP x86_64-elf-objdump HINTS "${_kos_tc_bin}" NO_DEFAULT_PATH REQUIRED)
find_program(CMAKE_NM      x86_64-elf-nm      HINTS "${_kos_tc_bin}" NO_DEFAULT_PATH REQUIRED)
find_program(CMAKE_READELF x86_64-elf-readelf HINTS "${_kos_tc_bin}" NO_DEFAULT_PATH REQUIRED)

# -fpie, as on qemu-x86_64: thread_locals keep the one access model tools/image-link.py places. No unwind tables but where C++ exceptions ask for
# them: a throw nothing catches stops at the runtime's own frames, which have none.
string(JOIN " " _kos_common -fpie -fno-stack-protector -fno-stack-clash-protection -fno-ident
       -fno-asynchronous-unwind-tables -fno-unwind-tables -ffunction-sections -fdata-sections)
kickos_toolchain_flags_init("${_kos_common}")
kickos_toolchain_bare_metal_rules()
