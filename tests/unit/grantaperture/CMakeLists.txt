# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The REAL kernel/grant/grant.cc over each chip's own chip_limits.h and chip_tables.h, written
# from its chip file for one arch and included ahead of everything else with that view's cases:
# the host build's own are the sim's. A third field names a view other than the chip's only one.
# The code-map answers are the selftest's own (code_map.cmake). An armv8a view translates.
set(_tool "${PROJECT_SOURCE_DIR}/tools/compose")
kickos_compose_inputs(_tool_inputs "${_tool}")
include("${PROJECT_SOURCE_DIR}/user/apps/common/selftest/code_map.cmake")
foreach(_pair IN ITEMS "rp2040:armv6m" "rp2350:armv7m" "esp32c6:rv32imac" "stm32f411:armv7m"
                       "mk64f:armv7m" "sam3x8e:armv7m" "xmc4800:armv7m" "rx72m:rxv3" "imxrt1062:armv7m"
                       "imx8mp:armv7m" "imx8mp:armv8a:imx8mp_a53" "virt_rv32:rv32imac" "mps2:armv7m"
                       "an505:armv7m" "esp32c6:rv32imac:esp32c6_lp")
  string(REPLACE ":" ";" _pair "${_pair}")
  list(GET _pair 0 _chip)
  list(GET _pair 1 _arch)
  set(_view "${_chip}")
  list(LENGTH _pair _fields)
  if(_fields EQUAL 3)
    list(GET _pair 2 _view)
  endif()
  set(_defs DEFINITIONS $<TARGET_PROPERTY:kickos_kernel,COMPILE_DEFINITIONS>)
  if(_arch STREQUAL "armv8a")
    set(_defs POSTURE KICKOS_HAVE_ASPACE=1 KICKOS_ARCH_IRQ_WINDOW=1)
  endif()
  set(_gen "${CMAKE_CURRENT_BINARY_DIR}/${_view}")
  set(_limits "${_gen}/include/kickos/chip_limits.h")
  set(_mmap "${_gen}/include/kickos/chip_mmap.h")
  set(_tables "${_gen}/chip/chip_tables.h")
  kickos_compose_python(_python "${_tool}" "${_gen}/venv" "${_gen}/tmp")
  add_custom_command(
    OUTPUT "${_mmap}" "${_limits}" "${_tables}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_gen}/tmp"
    COMMAND ${_python} -m kickos_compose chip "${PROJECT_SOURCE_DIR}/platform/${_chip}/chip.yaml" --arch ${_arch}
            --include-dir "${_gen}/include" --chip-dir "${_gen}/chip"
    DEPENDS "${PROJECT_SOURCE_DIR}/platform/${_chip}/chip.yaml" ${_tool_inputs}
    COMMENT "Writing the ${_chip} chip tables for grant_aperture_${_view}"
    VERBATIM)
  set_property(DIRECTORY APPEND PROPERTY ADDITIONAL_CLEAN_FILES "${_gen}")
  set(_main "${_gen}/aperture_${_view}.cc")
  file(CONFIGURE OUTPUT "${_main}" CONTENT "#include \"${_mmap}\"
#include \"${_limits}\"
#include \"${_tables}\"
#include \"${CMAKE_CURRENT_SOURCE_DIR}/cases/${_view}.h\"
#include \"${CMAKE_CURRENT_SOURCE_DIR}/aperture.cc\"
")
  set_source_files_properties("${_main}" PROPERTIES OBJECT_DEPENDS "${_mmap};${_limits};${_tables}")
  kickos_add_unit_test(NAME grant_aperture_${_view} TEST_PREFIX ${_view}.
    SOURCES "${_main}" "${_mmap}" "${_limits}" "${_tables}"
            "${PROJECT_SOURCE_DIR}/tests/unit/common/kpanic_seam.cc"
            "${PROJECT_SOURCE_DIR}/tests/unit/common/region_seam.cc"
            "${PROJECT_SOURCE_DIR}/kernel/grant/grant.cc"
    INCLUDES $<TARGET_PROPERTY:kickos_kernel,INCLUDE_DIRECTORIES>
             "${PROJECT_SOURCE_DIR}/tests/unit/common"
    ${_defs})
  # The ESP32-C6 node's real gate, renamed so the seam's arch_window_gate_open reaches it as CASE_GATE:
  # the HP's in the esp32c6 view, the LP's in esp32c6_lp.
  if(_chip STREQUAL "esp32c6")
    set(_lp 0)
    if(_view STREQUAL "esp32c6_lp")
      set(_lp 1)
    endif()
    set(_gate "${_gen}/window_gate_${_view}.cc")
    file(CONFIGURE OUTPUT "${_gate}" CONTENT "#include \"${_mmap}\"
#define KICKOS_RV32_LP ${_lp}
#define arch_window_gate_open c6_window_gate_open
#include \"${PROJECT_SOURCE_DIR}/arch/riscv/chip/esp32c6/window_gate.cc\"
")
    set_source_files_properties("${_gate}" PROPERTIES OBJECT_DEPENDS "${_mmap}")
    target_sources(grant_aperture_${_view} PRIVATE "${_gate}")
  endif()
  kickos_code_map("${_view}" _blocks _answers)
  if(_blocks)
    target_compile_definitions(grant_aperture_${_view} PRIVATE "GRANT_CODE_MAP_BLOCKS=${_blocks}"
                                                               "GRANT_CODE_MAP_ANSWERS=${_answers}")
  endif()
  target_compile_options(grant_aperture_${_view} PRIVATE -ffunction-sections -fdata-sections)
  target_link_options(grant_aperture_${_view} PRIVATE -Wl,--gc-sections)
endforeach()
