# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The driver witnesses, installed-package style, on the presets that name their systems, each a
# path relative to the source root. KICKOS_WITNESS_ROOT_DEPTH
# (tests/integration/gates/composition_witness.cmake) has the restart witness measure the init's depth too.

set(KICKOS_DRIVER_WITNESS_SYSTEM "" CACHE STRING
    "The driver restart witness's composition, relative to the source root, or empty for none")
set(KICKOS_CONSOLE_WITNESS_SYSTEM "" CACHE STRING
    "The console restart witness's composition, relative to the source root, or empty for none")
set(KICKOS_DRIVER_LATE_SYSTEM "" CACHE STRING
    "The late driver's witness's composition, relative to the source root, or empty for none")
set(KICKOS_DRIVER_TWIN_SYSTEM "" CACHE STRING
    "The twin witness's composition, relative to the source root, or empty for none")

kickos_qemu_machine("${KICKOS_BOARD}" _dw_env _dw_machine)
if(_dw_machine STREQUAL "")
  return()
endif()
set(_dw_depth "")
if(KICKOS_WITNESS_ROOT_DEPTH)
  set(_dw_depth depth)
endif()
foreach(_dw_row IN ITEMS
        "driver_restart|${KICKOS_DRIVER_WITNESS_SYSTEM}|${_dw_depth}"
        "console_restart|${KICKOS_CONSOLE_WITNESS_SYSTEM}|"
        "driver_late|${KICKOS_DRIVER_LATE_SYSTEM}|"
        "driver_twin|${KICKOS_DRIVER_TWIN_SYSTEM}|")
  string(REGEX MATCH "^(.*)\\|(.*)\\|(.*)$" _ "${_dw_row}")
  set(_dw_name "${CMAKE_MATCH_1}")
  set(_dw_system "${CMAKE_MATCH_2}")
  set(_dw_args ${CMAKE_MATCH_3})
  if(_dw_system STREQUAL "")
    continue()
  endif()
  set(_dw_script "${PROJECT_SOURCE_DIR}/tests/integration/check_${_dw_name}.sh")
  add_test(NAME ${_tag}_${_dw_name}
    COMMAND "${CMAKE_COMMAND}" -E env ${_dw_env} QEMU_MACHINE=${_dw_machine} "${_dw_script}"
            "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}" "${CMAKE_COMMAND}"
            "${PROJECT_SOURCE_DIR}/${_dw_system}" ${_dw_args})
  set_tests_properties(${_tag}_${_dw_name} PROPERTIES SKIP_RETURN_CODE 77)
  kickos_boot_timeout(${_tag}_${_dw_name} "${_dw_script}" WORK 300)
endforeach()
