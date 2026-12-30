# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# kickos_chip_headers(<chip> <board> <arch> <include_out> <chip_out> [<node>])
#   Writes the headers a build of <board> generates, under this directory's build tree, and gives the
#   directory of its <kickos/...> ones and that of the others. <node> makes them those of that node of an
#   AMP partition. A test of a chip's user code reads them
#   in place of the host build's own, which are the sim's. They exist once the build has run, so a
#   test lists KICKOS_CHIP_HEADERS_<board> among its sources.
function(kickos_chip_headers chip board arch include_out chip_out)
  set(_tool "${PROJECT_SOURCE_DIR}/tools/compose")
  kickos_compose_inputs(_tool_inputs "${_tool}")
  set(_gen "${CMAKE_CURRENT_BINARY_DIR}/chip_${board}")
  set(_platform "${PROJECT_SOURCE_DIR}/platform/${chip}")
  set(_node "")
  if(ARGC GREATER 5)
    set(_node --node ${ARGV5})
  endif()
  set(_headers "${_gen}/include/kickos/chip_limits.h" "${_gen}/include/kickos/chip_mmap.h"
               "${_gen}/chip/board_devices.h" "${_gen}/chip/gpio_tables.h")
  kickos_compose_python(_python "${_tool}" "${_gen}/venv" "${_gen}/tmp")
  add_custom_command(
    OUTPUT ${_headers}
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_gen}/tmp"
    COMMAND ${_python} -m kickos_compose chip "${_platform}/${board}.yaml" --arch ${arch} ${_node}
            --include-dir "${_gen}/include" --chip-dir "${_gen}/chip"
    DEPENDS "${_platform}/${board}.yaml" "${_platform}/chip.yaml" ${_tool_inputs}
    COMMENT "Writing the ${board} headers for a host test"
    VERBATIM)
  set_property(DIRECTORY APPEND PROPERTY ADDITIONAL_CLEAN_FILES "${_gen}")
  set(${include_out} "${_gen}/include" PARENT_SCOPE)
  set(${chip_out} "${_gen}/chip" PARENT_SCOPE)
  set(KICKOS_CHIP_HEADERS_${board} "${_headers}" PARENT_SCOPE)
endfunction()
