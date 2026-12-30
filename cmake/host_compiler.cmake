# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The PC's own compiler beside the project's, for the sim: CMAKE_CXX_COMPILER builds its programs
# (cmake/toolchain-sim.cmake), and this one the kernel, arch/sim, the unit tests and the final link,
# which makes a Linux executable. It is cc and c++, or what KICKOS_HOST_C_COMPILER and
# KICKOS_HOST_CXX_COMPILER name.
#
# CMake keeps one compiler per language for a project, and takes the command that runs it from the
# directory it is in: kickos_host_directory() states this compiler's there.

find_program(KICKOS_HOST_C_COMPILER   NAMES cc gcc
             DOC "The PC's C compiler, which links the sim")
find_program(KICKOS_HOST_CXX_COMPILER NAMES c++ g++
             DOC "The PC's C++ compiler, which builds the sim's kernel and the unit tests")
set(KICKOS_HOST_FLAGS "" CACHE STRING
    "Flags of the PC's compiler beside a target's own, in every compile and link it does")

if(NOT KICKOS_HOST_C_COMPILER OR NOT KICKOS_HOST_CXX_COMPILER)
  message(FATAL_ERROR "KickOS: no C and C++ compiler of this PC's own was found, which build the "
    "sim's kernel. Install them (g++), or name them in KICKOS_HOST_C_COMPILER and "
    "KICKOS_HOST_CXX_COMPILER.")
endif()
# clang refuses the kernel's sources, and `constinit` and <span> came with GCC 10. The build is proved
# on GCC 13, 15 and 16.
execute_process(COMMAND "${KICKOS_HOST_CXX_COMPILER}" -x c++ -dM -E /dev/null
                OUTPUT_VARIABLE _kos_host_macros ERROR_QUIET)
if(_kos_host_macros MATCHES "#define __clang__ "
   OR NOT _kos_host_macros MATCHES "#define __GNUC__ ([0-9]+)" OR CMAKE_MATCH_1 LESS 10)
  message(FATAL_ERROR "KickOS: ${KICKOS_HOST_CXX_COMPILER} is not GCC 10 or newer, which builds the "
    "sim's kernel, beside the KickOS toolchain that builds its programs. Install it (g++), or name it "
    "with -DKICKOS_HOST_CXX_COMPILER=<path>.")
endif()

# The programs' half of a UBSan build stops at its first error with an illegal instruction, whose
# fault report names the address: UBSan's own report runs in the PC's libraries, which a program
# does not call. The kernel's half reports the file and the line.
option(KICKOS_UBSAN "Build the sim with UBSan, which stops it at the first undefined behaviour" OFF)
set(KICKOS_UBSAN_PROGRAM_FLAGS "-fsanitize=undefined -fsanitize-trap=undefined")
set(_kos_host_own "${KICKOS_HOST_FLAGS}")
if(KICKOS_UBSAN)
  string(APPEND _kos_host_own " -fsanitize=undefined -fno-sanitize-recover=all")
endif()
set(KICKOS_HOST_LINK_FLAGS "${_kos_host_own}" CACHE INTERNAL
    "What the PC's compiler takes in every compile and link")

# kickos_host_directory()
#   Every target of the calling directory, and of those under it, is built by the PC's compiler.
macro(kickos_host_directory)
  if(NOT CMAKE_GENERATOR MATCHES "Ninja|Makefiles")
    message(FATAL_ERROR "KickOS: the sim takes two compilers in one build, which CMake's "
      "'${CMAKE_GENERATOR}' generator cannot give a directory. Configure with -G Ninja.")
  endif()
  set(CMAKE_C_FLAGS "${KICKOS_HOST_LINK_FLAGS}")
  set(CMAKE_ASM_FLAGS "${KICKOS_HOST_LINK_FLAGS}")
  # A package of the PC's names /usr/include, which this compiler takes for itself: named again,
  # ahead of its C++ headers, it hides the C ones they include next.
  set(CMAKE_C_IMPLICIT_INCLUDE_DIRECTORIES /usr/include)
  set(CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES /usr/include)
  # Stated, since CMake leaves out the flag of a standard its own compiler takes by default.
  set(CMAKE_CXX_FLAGS "-std=gnu++20 ${KICKOS_HOST_LINK_FLAGS}")
  foreach(_kos_lang C CXX ASM)
    set(_kos_host "\"${KICKOS_HOST_C_COMPILER}\"")
    if(_kos_lang STREQUAL "CXX")
      set(_kos_host "\"${KICKOS_HOST_CXX_COMPILER}\"")
    endif()
    set(CMAKE_${_kos_lang}_COMPILE_OBJECT
        "${_kos_host} <DEFINES> <INCLUDES> <FLAGS> -o <OBJECT> -c <SOURCE>")
    set(CMAKE_${_kos_lang}_LINK_EXECUTABLE
        "${_kos_host} <FLAGS> <LINK_FLAGS> <OBJECTS> -o <TARGET> <LINK_LIBRARIES> -pthread")
  endforeach()
endmacro()

# kickos_host_links(<out> <flags>)
#   Whether the PC's C++ compiler builds and links a program with <flags>, as its cache entry <out>.
function(kickos_host_links out flags)
  if(DEFINED CACHE{${out}})
    return()
  endif()
  set(_dir "${CMAKE_BINARY_DIR}/CMakeFiles/kickos-host-links")
  file(WRITE "${_dir}/${out}.cc" "int main() { return 0; }\n")
  separate_arguments(_flags NATIVE_COMMAND "${flags}")
  execute_process(COMMAND "${KICKOS_HOST_CXX_COMPILER}" ${_flags} "${_dir}/${out}.cc"
                          -o "${_dir}/${out}"
                  RESULT_VARIABLE _rc OUTPUT_QUIET ERROR_QUIET)
  set(_links OFF)
  if(_rc EQUAL 0)
    set(_links ON)
  endif()
  set(${out} ${_links} CACHE INTERNAL "The PC's C++ compiler links ${flags}")
endfunction()

# kickos_host_package(<name>)
#   find_package(<name> CONFIG) for a package built for the PC, which the sim's own platform, a
#   board's, does not look for in the PC's own directories. Sets <name>_FOUND.
function(kickos_host_package name)
  execute_process(COMMAND "${KICKOS_HOST_CXX_COMPILER}" -print-multiarch
                  OUTPUT_VARIABLE CMAKE_LIBRARY_ARCHITECTURE OUTPUT_STRIP_TRAILING_WHITESPACE
                  ERROR_QUIET)
  # The PC's C library holds the threads its packages ask CMake for. CMake would ask the programs'.
  set(CMAKE_HAVE_PTHREAD_H TRUE)
  set(CMAKE_HAVE_LIBC_PTHREAD TRUE)
  find_package(${name} QUIET CONFIG PATHS /usr/local /usr /usr/lib64/cmake /usr/local/lib64/cmake)
  set(${name}_FOUND ${${name}_FOUND} PARENT_SCOPE)
endfunction()
