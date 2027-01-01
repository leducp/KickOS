# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# system/service/uart, the UART driver, against a scripted kernel and a model of its UART: its main comes
# in under a name of its own, apart from the gate's, and its exit is the gate's. HOST-ONLY: program.cc defines
# public kos_* names. crlf is a board whose console expands a newline.
set(_uart "${PROJECT_SOURCE_DIR}/system/service/uart/uart.cc")
set_source_files_properties("${_uart}" DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  PROPERTIES COMPILE_DEFINITIONS "main=uart_main")
foreach(_crlf "raw;0" "crlf;1")
  list(GET _crlf 0 _crlf_name)
  list(GET _crlf 1 _crlf_value)
  kickos_add_unit_test(NAME uartprogram_${_crlf_name} TEST_PREFIX "${_crlf_name}."
    SOURCES program.cc "${_uart}" "${PROJECT_SOURCE_DIR}/user/src/console_ring.cc"
            "${PROJECT_SOURCE_DIR}/user/src/server.cc"
    INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
             "${PROJECT_SOURCE_DIR}/kernel/include" "${PROJECT_BINARY_DIR}/generated/include"
    POSTURE KICKOS_CONSOLE_CRLF=${_crlf_value})
  target_link_options(uartprogram_${_crlf_name} PRIVATE "LINKER:--wrap=exit")
endforeach()
