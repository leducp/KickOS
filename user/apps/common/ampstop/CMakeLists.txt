# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A node that stops, seen from the nodes that go on: ampstop_<n> is the image every node of one
# partition runs, node n being the one that outlives the others.
set(_ampstop_systems "${CMAKE_CURRENT_SOURCE_DIR}/systems/${KICKOS_BOARD}/${KICKOS_CONFIG_VARIANT}")
math(EXPR _ampstop_top "${KICKOS_AMP_NODES} - 1")
set(_ampstop_nodes "")
foreach(_node RANGE 0 ${_ampstop_top})
  list(APPEND _ampstop_nodes "${_ampstop_systems}/node${_node}.yaml")
endforeach()

# Both directions of a pair; of three nodes, the one whose two peers stop in turn.
set(_ampstop_lasts ${_ampstop_top})
if(KICKOS_AMP_NODES EQUAL 2)
  set(_ampstop_lasts 0 1)
endif()
add_executable(ampstop_caller caller.cc)
target_link_libraries(ampstop_caller PRIVATE kickos)
kickos_program_link(ampstop_caller)
add_executable(ampstop_watcher watcher.cc)
target_link_libraries(ampstop_watcher PRIVATE kickos)
kickos_program_link(ampstop_watcher)

set(_ampstop_before "")
foreach(_last IN LISTS _ampstop_lasts)
  set(_image ampstop_${_last})
  add_executable(${_image} main.cc)
  target_compile_definitions(${_image} PRIVATE AMPSTOP_LAST=${_last}u)
  kickos_app_system(${_image} PARTITION ${_ampstop_nodes} SYSTEM ampstop_system)
  kickos_emit_image(${_image})
  if(NOT KICKOS_AMP_NODE_ID EQUAL 0)
    continue()
  endif()

  set(_ampstop_peers "")
  foreach(_node RANGE 1 ${_ampstop_top})
    list(APPEND _ampstop_peers ${_image})
  endforeach()
  set(_ampstop_artefact "${PROJECT_BINARY_DIR}/kickos-partition-${_image}.elf")
  # One peer tree for both artefacts, so the second waits for the first.
  add_custom_command(OUTPUT "${_ampstop_artefact}"
    COMMAND "${PROJECT_SOURCE_DIR}/tools/amp/build-partition.sh"
            "${CMAKE_COMMAND}" "${CMAKE_GENERATOR}" "${PROJECT_SOURCE_DIR}"
            "${PROJECT_BINARY_DIR}/amp-peers-stop"
            "${CMAKE_OBJCOPY}" "${CMAKE_LINKER}" "${CMAKE_READELF}" "${CMAKE_OBJDUMP}"
            "${CMAKE_TOOLCHAIN_FILE}" "${CMAKE_BUILD_TYPE}"
            "${_ampstop_artefact}" "${KICKOS_BOARD}" "${KICKOS_CONFIG_VARIANT}"
            "$<TARGET_FILE:${_image}>" ${_ampstop_peers}
    DEPENDS ${_image} ${_ampstop_before}
    COMMENT "assembling the partition node ${_last} outlives" VERBATIM)
  add_custom_target(amp_partition_${_image} DEPENDS "${_ampstop_artefact}")
  set_target_properties(${_image} PROPERTIES KICKOS_AMP_ARTEFACT "${_ampstop_artefact}")
  set(_ampstop_before "${_ampstop_artefact}")
endforeach()
