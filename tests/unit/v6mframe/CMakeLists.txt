# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Which stacked frames the v6-M fault reporter reads, over the backend's own predicate and the
# kernel's real bounds, kickos_fault_frame_trusted and kickos_fault_frame_on_kernel_stack. No
# armv6m emulator enforces memory, so no image witnesses it.
set(_v6f_header "${PROJECT_SOURCE_DIR}/arch/arm/armv6m/include/kickos/arch/armv6m_fault_frame.h")
if(NOT EXISTS "${_v6f_header}")
  message(FATAL_ERROR "KickOS: ${_v6f_header} is gone, so v6m_fault_frame would witness nothing.")
endif()
kickos_add_kseam(kickos_kseam_kstack POSTURE KICKOS_KERNEL_STACKS=1)
target_compile_options(kickos_kseam_kstack PUBLIC
  -include "${CMAKE_CURRENT_SOURCE_DIR}/kstack_context.h")
kickos_add_unit_test(NAME v6m_fault_frame SOURCES frame.cc
  DEFINITIONS "KICKOS_V6M_FAULT_FRAME_H=\"${_v6f_header}\""
  LIBRARIES kickos_kseam_kstack)

# Which stacked frames the v7-M fault reporter reads: the CFSR alone decides, over the backend's
# own predicate.
set(_v7f_header "${PROJECT_SOURCE_DIR}/arch/arm/armv7m/include/kickos/arch/armv7m_fault_frame.h")
if(NOT EXISTS "${_v7f_header}")
  message(FATAL_ERROR "KickOS: ${_v7f_header} is gone, so v7m_fault_frame would witness nothing.")
endif()
kickos_add_unit_test(NAME v7m_fault_frame SOURCES frame_v7m.cc
  DEFINITIONS "KICKOS_V7M_FAULT_FRAME_H=\"${_v7f_header}\""
              "KICKOS_ARM_EXC_RETURN_H=\"${PROJECT_SOURCE_DIR}/arch/arm/common/exc_return.h\""
              "KICKOS_V7M_ENTRY_FAULT_H=\"${PROJECT_SOURCE_DIR}/arch/arm/armv7m/entry_fault.h\""
  INCLUDES "${PROJECT_SOURCE_DIR}/arch/arm/armv7m/include")
