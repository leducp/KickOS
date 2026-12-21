# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Witness of the transmit-empty and receive interrupts behind the board's packaged IRQ UART
# console driver (tests/integration/check_uartirq.sh). Above one kernel core the driver runs on
# core 1.
set(_uartirqwit_system "systems/${KICKOS_BOARD}.yaml")
if(KICKOS_KERNEL_CORES GREATER 1
   AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/systems/${KICKOS_BOARD}-core1.yaml")
  set(_uartirqwit_system "systems/${KICKOS_BOARD}-core1.yaml")
endif()
add_executable(uartirqwit main.cc)
kickos_app_system(uartirqwit COMPOSITION ${_uartirqwit_system})
kickos_emit_image(uartirqwit)
