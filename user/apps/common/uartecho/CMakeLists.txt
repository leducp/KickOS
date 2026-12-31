# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Opens the board's /dev/uart1 by name and echoes a line through a loop inside the chip, with no wire. Its
# composition runs no driver.
add_executable(uartecho main.cc)
target_include_directories(uartecho PRIVATE "${PROJECT_BINARY_DIR}/generated/chip")
set(_mcr 0)
if(KICKOS_CHIP STREQUAL "cv1800b")
  set(_mcr 1)
  target_include_directories(uartecho PRIVATE "${PROJECT_SOURCE_DIR}/arch/riscv/chip/cv1800b")
endif()
set(_c6 0)
if(KICKOS_CHIP STREQUAL "esp32c6")
  set(_c6 1)
endif()
target_compile_definitions(uartecho PRIVATE KICKOS_CHIP_NAMESPACE=${KICKOS_CHIP_NAMESPACE} KICKOS_UARTECHO_C6=${_c6}
                           KICKOS_UARTECHO_MCR=${_mcr})
kickos_link_class_backends(uartecho uart)
kickos_app_system(uartecho COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(uartecho)
kickos_app_judge(uartecho tests/integration/check_uartecho.sh)
