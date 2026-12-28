# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Opens the board's /dev/uart1 by name through the chip's UART engine and writes one line to it
# (tests/integration/check_uartname.sh). Its composition runs no driver.
add_executable(uartname main.cc)
kickos_link_class_backends(uartname uart)
kickos_app_system(uartname COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(uartname)
