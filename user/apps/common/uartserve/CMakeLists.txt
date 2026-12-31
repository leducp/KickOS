# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The board's /dev/uart1: served beside the kernel's console, beside a second instance of the same driver
# that takes the console, and driven by the program itself
# (tests/integration/check_uartserve.sh, and check_uartserve_board.sh on a board).
foreach(_form IN ITEMS "" -console -own)
  if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/systems/${KICKOS_BOARD}${_form}.yaml")
    continue()
  endif()
  string(REPLACE "-" "_" _t "uartserve${_form}")
  add_executable(${_t} main.cc)
  if(_form STREQUAL "-own")
    kickos_link_class_backends(${_t} uart)
    target_compile_definitions(${_t} PRIVATE UARTSERVE_OWN=1)
  else()
    target_compile_definitions(${_t} PRIVATE UARTSERVE_OWN=0)
  endif()
  target_compile_definitions(${_t} PRIVATE "UARTSERVE_CONSOLE=$<STREQUAL:${_form},-console>")
  kickos_app_system(${_t} COMPOSITION systems/${KICKOS_BOARD}${_form}.yaml)
  kickos_emit_image(${_t})
  if(KICKOS_BOARD MATCHES "^esp32|^milkv-duo$")
    kickos_app_judge(${_t} tests/integration/check_uartserve_board.sh)
  endif()
endforeach()
