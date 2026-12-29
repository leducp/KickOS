# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The uart program checks the rights of its two clients and tells each only what those let it know, as the
# console of its system or over a loopback UART (tests/integration/check_progconsole.sh); -badname, a
# console's program that cannot open its UART.
foreach(_form IN ITEMS "" -badname)
  if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/systems/${KICKOS_BOARD}${_form}.yaml")
    continue()
  endif()
  string(REPLACE "-" "_" _t "progconsole${_form}")
  add_executable(${_t} main.cc)
  kickos_app_system(${_t} COMPOSITION systems/${KICKOS_BOARD}${_form}.yaml)
  kickos_emit_image(${_t})
endforeach()
