# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Opens the board's /dev/uart1 by name and echoes a line through the GPIO matrix, with no wire. The
# engine comes from the console driver's library, which its composition does not run.
add_executable(uartecho main.cc)
target_include_directories(uartecho PRIVATE "${PROJECT_BINARY_DIR}/generated/chip")
set(_engine kickos_lx6uart)
set(_c6 0)
if(KICKOS_CHIP STREQUAL "esp32c6")
  set(_engine kickos_c6uart)
  set(_c6 1)
endif()
target_compile_definitions(uartecho PRIVATE KICKOS_CHIP_NAMESPACE=${KICKOS_CHIP_NAMESPACE} KICKOS_UARTECHO_C6=${_c6})
target_link_libraries(uartecho PRIVATE ${_engine})
kickos_app_system(uartecho COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(uartecho)
kickos_app_judge(uartecho tests/integration/check_uartecho.sh)
