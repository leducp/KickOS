# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The shipped uart program killed after it has served, then restarted (tests/integration/check_uartdeath.sh,
# tests/integration/check_uartwatch.sh). uart_mortal is its very source over two calls that also obey a
# byte the clients send (mortal.cc).
add_executable(uart_mortal mortal.cc "${PROJECT_SOURCE_DIR}/system/service/uart/uart.cc")
set_source_files_properties("${PROJECT_SOURCE_DIR}/system/service/uart/uart.cc" PROPERTIES
  COMPILE_DEFINITIONS "kos_server_next=mortal_server_next;kos_uart_write=mortal_uart_write")
kickos_link_class_backends(uart_mortal uart)
target_link_libraries(uart_mortal PRIVATE KickOS::kickos)

add_executable(uartdeath main.cc)
kickos_app_system(uartdeath COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(uartdeath)

# The client of uartwatch over it.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/systems/${KICKOS_BOARD}-watch.yaml")
  add_executable(uartdeath_watch "${CMAKE_CURRENT_SOURCE_DIR}/../uartwatch/main.cc")
  target_compile_definitions(uartdeath_watch PRIVATE UARTWATCH_AHEAD=200u)
  kickos_app_system(uartdeath_watch COMPOSITION systems/${KICKOS_BOARD}-watch.yaml)
  kickos_emit_image(uartdeath_watch)
endif()
