# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Console reclaim witness: two images sharing one composition whose console main starts itself, the
# park arm (KICKOS_RW_MODE=0) and the drain arm (1), then the init arm.
if(KICKOS_CONSOLE STREQUAL "none" OR KICKOS_CONSOLE STREQUAL "rtt")
  message(STATUS
    "KickOS: reclaimwit skipped: KICKOS_CONSOLE=${KICKOS_CONSOLE} leaves the chip console "
    "path compiled out, so a console reclaim is not observable. Build it with "
    "-DKICKOS_CONSOLE=chip.")
  return()
endif()
if(NOT TARGET appsink)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../sinkdrv" "${CMAKE_CURRENT_BINARY_DIR}/sinkdrv")
endif()
foreach(_mode 0 1)
  set(_target reclaimwit)
  if(_mode EQUAL 1)
    set(_target reclaimwit_drain)
  endif()
  add_executable(${_target} main.cc)
  kickos_app_system(${_target} COMPOSITION system.yaml SYSTEM reclaimwit_system)
  kickos_emit_image(${_target})
  target_include_directories(${_target} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
  target_compile_definitions(${_target} PRIVATE KICKOS_RW_MODE=${_mode})
  if(KICKOS_CONSOLE STREQUAL "both")
    target_compile_definitions(${_target} PRIVATE KICKOS_RW_RTT=1)
  endif()
endforeach()
# The init's own fault, where a thread's fault does not end the system at once. The sim's host runs
# the constructors before the kernel.
if(KICKOS_FAULT_OUTCOME STREQUAL "thread-kill" AND NOT KICKOS_ARCH STREQUAL "sim")
  add_executable(reclaimwit_init init_main.cc init_fault.cc)
  kickos_app_system(reclaimwit_init COMPOSITION init.yaml)
  kickos_emit_image(reclaimwit_init)
endif()
