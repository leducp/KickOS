# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

add_executable(fault main.cc)
target_link_libraries(fault PRIVATE KickOS::kickos KickOS::system_default)
kickos_emit_image(fault)

# A divide by zero where no fault is isolated and the core traps it, so the dump is the only
# report. Where faults are isolated faultsurvive's divide arms judge it.
if(NOT KICKOS_FAULT_ISOLATION AND KICKOS_ARCH MATCHES "^(armv6m|lx6)$")
  foreach(_width 32 64)
    set(_name fault_div0)
    if(_width EQUAL 64)
      set(_name fault_ldiv0)
    endif()
    add_executable(${_name} main.cc)
    target_compile_definitions(${_name} PRIVATE KICKOS_FAULT_DIVIDE=${_width})
    target_link_libraries(${_name} PRIVATE KickOS::kickos KickOS::system_default)
    kickos_emit_image(${_name})
  endforeach()
endif()

# `fault` over a kernel whose EL2 leaves one EL0 instruction trapping (arch/CMakeLists.txt), so
# the fault reaches EL1 through the EL2 trap path.
if(TARGET kickos_arm64_el2_witness)
  add_executable(fault_el2 main.cc)
  target_compile_definitions(fault_el2 PRIVATE KICKOS_FAULT_EL2_TRAP)
  target_link_libraries(fault_el2 PRIVATE KickOS::kickos KickOS::system_default)
  set_target_properties(fault_el2 PROPERTIES
    KICKOS_IMAGE_KERNEL_OBJECTS "$<TARGET_OBJECTS:kickos_arm64_el2_witness>")
  add_dependencies(fault_el2 kickos_arm64_el2_witness)
  set_property(TARGET fault_el2 APPEND PROPERTY LINK_DEPENDS
    "$<TARGET_OBJECTS:kickos_arm64_el2_witness>")
  kickos_emit_image(fault_el2)
endif()
