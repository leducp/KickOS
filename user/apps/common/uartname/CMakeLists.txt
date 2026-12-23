# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Opens the board's /dev/uart1 by name through the chip's UART engine and writes one line to it
# (tests/integration/check_uartname.sh). The engine comes from the console driver's library,
# which its composition does not run.
add_executable(uartname main.cc)
target_link_libraries(uartname PRIVATE kickos_pl011uart)
kickos_app_system(uartname COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(uartname)
