# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A client that waits on the served UART it watches, over a driver with no hardware.

foreach(_form IN ITEMS uartwatch uartwatch_intask)
  if(NOT TARGET ${_form})
    continue()
  endif()
  set(_starts 2)
  if(_form STREQUAL "uartwatch_intask")
    set(_starts 1)
  endif()
  if(KICKOS_ARCH STREQUAL "sim")
    add_test(NAME sim_${_form}
      COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_uartwatch.sh" "$<TARGET_FILE:${_form}>" ${_starts})
    set_tests_properties(sim_${_form} PROPERTIES TIMEOUT 60)
  else()
    kickos_add_qemu_test(TARGET ${_form} SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_uartwatch.sh"
      ARGS ${_starts})
  endif()
endforeach()
