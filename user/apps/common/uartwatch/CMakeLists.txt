# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A client that waits on what it watches, over a UART with no hardware
# (tests/integration/check_uartwatch.sh).
add_executable(uartwatch main.cc)
add_executable(loopuart loopuart.cc)
target_link_libraries(loopuart PRIVATE kickos)
kickos_app_system(uartwatch COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(uartwatch)
