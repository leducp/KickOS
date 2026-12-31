# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A node that stops, on the partitions `ampstop` is built for: one boot per node that outlives the
# others.
#
# The nodes given no console of their own: their tasks write through node 0's relay.
set(_ampstop_mute "")
string(REPLACE "," ";" _ampstop_uarts "${KICKOS_AMP_CONSOLE_UART_LIST}")
set(_node 0)
foreach(_uart IN LISTS _ampstop_uarts)
  if(_uart LESS 0)
    list(APPEND _ampstop_mute ${_node})
  endif()
  math(EXPR _node "${_node} + 1")
endforeach()
list(JOIN _ampstop_mute "," _ampstop_mute)
# An empty argument is lost on the way to the script.
if(_ampstop_mute STREQUAL "")
  set(_ampstop_mute none)
endif()
foreach(_last RANGE 0 31)
  if(NOT TARGET ampstop_${_last})
    continue()
  endif()
  if(NOT KICKOS_AMP_NODE_ID EQUAL 0)
    kickos_unbooted(ampstop_${_last} "node 0's build boots the partition, not this node's")
    continue()
  endif()
  get_target_property(_ampstop_artefact ampstop_${_last} KICKOS_AMP_ARTEFACT)
  # It begins by building the artefact, which may not race another build of this tree.
  kickos_add_qemu_test(NAME amp_stop_${_last} TARGET ampstop_${_last}
    SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_ampstop.sh"
    ARGS "${CMAKE_COMMAND}" "${CMAKE_BINARY_DIR}" "${_ampstop_artefact}" ${KICKOS_AMP_NODES} ${_last}
         "${_ampstop_mute}"
    WORK 900)
  if(TEST amp_stop_${_last})
    set_tests_properties(amp_stop_${_last} PROPERTIES RUN_SERIAL TRUE)
  endif()
  # Node 1 left out: node 0 alone of a pair, two nodes of three.
  if(_last EQUAL 1)
    continue()
  endif()
  kickos_add_qemu_test(NAME amp_absent_1 TARGET ampstop_${_last}
    SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_ampstop.sh"
    ARGS "${CMAKE_COMMAND}" "${CMAKE_BINARY_DIR}" "${_ampstop_artefact}" ${KICKOS_AMP_NODES} ${_last}
         "${_ampstop_mute}" 1 "${CMAKE_OBJCOPY}" "${CMAKE_LINKER}" "${CMAKE_READELF}" "${CMAKE_OBJDUMP}"
    WORK 900)
  if(TEST amp_absent_1)
    set_tests_properties(amp_absent_1 PROPERTIES RUN_SERIAL TRUE)
  endif()
endforeach()
