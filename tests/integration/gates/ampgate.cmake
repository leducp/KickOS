# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The partition gate witness, on the emulated boards whose nodes the hardware holds to their own
# memory. Its kernels are built with KICKOS_WITNESS_AMP_GATE in a scratch tree of this preset; this
# build carries none.
if(NOT KICKOS_ARCH STREQUAL "rv64imac" OR NOT KICKOS_AMP_OWN_IMAGE OR NOT KICKOS_AMP_NODE_ID EQUAL 0)
  return()
endif()
kickos_qemu_machine("${KICKOS_BOARD}" _ag_env _ag_machine)
if(_ag_machine STREQUAL "")
  return()
endif()
set(_ag_bound 60)
add_test(NAME amp_gate
  COMMAND "${CMAKE_COMMAND}" -E env ${_ag_env} QEMU_MACHINE=${_ag_machine} QEMU_TIMEOUT=${_ag_bound}
          "${PROJECT_SOURCE_DIR}/tests/integration/check_amp_gate.sh" "${PROJECT_SOURCE_DIR}"
          "${CMAKE_COMMAND}" "${_fs_preset_key}" "${PROJECT_BINARY_DIR}/amp-gate-witness")
kickos_boot_timeout(amp_gate "${PROJECT_SOURCE_DIR}/tests/integration/check_amp_gate.sh"
  BOOTS 4 BOUND ${_ag_bound} WORK 600)
