# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A client of the packaged UART driver serving the board's /dev/uart1: beside the kernel's console, and
# beside a second instance of the same driver that takes the console
# (tests/integration/check_uartserve.sh, and check_uartserve_board.sh on a board).
foreach(_console IN ITEMS "" -console)
  string(REPLACE "-" "_" _t "uartserve${_console}")
  add_executable(${_t} main.cc)
  kickos_app_system(${_t} COMPOSITION systems/${KICKOS_BOARD}${_console}.yaml)
  kickos_emit_image(${_t})
  if(KICKOS_BOARD MATCHES "^esp32")
    kickos_app_judge(${_t} tests/integration/check_uartserve_board.sh)
  endif()
endforeach()
