# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Built only where the board compiles TLS: elsewhere the thread_local is a link error naming
# __aeabi_read_tp, which is the intended diagnostic but not a fleet build failure.
add_executable(tlsprobe main.cc)
target_include_directories(tlsprobe PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
# Without exceptions: a thread_local destructor that prints would otherwise link the exception
# runtime.
set_source_files_properties(main.cc PROPERTIES COMPILE_OPTIONS -fno-exceptions)
add_executable(tlsprobe_peer peer.cc)
target_link_libraries(tlsprobe_peer PRIVATE kickos)
# main reserves the stack it hands a worker, half a stride, where main.cc has that worker.
set(TLSPROBE_RAM "")
if(NOT KICKOS_ARCH MATCHES "^(armv[67]m|rxv3)$")
  kickos_pow2_ceil("${KICKOS_USER_STACK_SIZE}" _tlsprobe_stride)
  math(EXPR _tlsprobe_half "${_tlsprobe_stride} / 2")
  kickos_app_ram(TLSPROBE_RAM ${_tlsprobe_half} ", ")
endif()
configure_file(system.yaml.in "${CMAKE_CURRENT_BINARY_DIR}/system.yaml" @ONLY)
kickos_app_system(tlsprobe COMPOSITION "${CMAKE_CURRENT_BINARY_DIR}/system.yaml")
kickos_emit_image(tlsprobe)
# Six task images, where the ROM boots esptool's image format, whose segment count is bounded.
# A single-node build only: an AMP node's slice seats fewer threads than its six tasks.
if(DEFINED KICKOS_CHIP_ESPTOOL_IMAGE AND NOT KICKOS_AMP_NODE)
  add_executable(tlsprobe_wide main.cc)
  target_include_directories(tlsprobe_wide PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
  kickos_app_system(tlsprobe_wide COMPOSITION system_wide.yaml SYSTEM tlsprobe_wide_system)
  kickos_emit_image(tlsprobe_wide)
endif()
