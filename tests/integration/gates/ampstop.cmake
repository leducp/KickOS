# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A node that stops, on the partitions `ampstop` is built for: one boot per node that outlives the
# others.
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
    WORK 900)
  if(TEST amp_stop_${_last})
    set_tests_properties(amp_stop_${_last} PROPERTIES RUN_SERIAL TRUE)
  endif()
endforeach()
