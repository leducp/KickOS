# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A client that waits on what it watches, over a UART driver with no hardware
# (tests/integration/check_uartwatch.sh): the driver in a task of its own, and inside the client's where
# the build lets a task run a driver with a ring block.
kickos_add_driver(loopuart SOURCES loopuart.cc LOCAL
                  BLOCK ${KICKOS_UART_BLOCK_SIZE} INIT block_init
                  BARRIER 1 READY uart::KOS_UART_READY_OFFSET POSTURE retain EVENTS START loopuart_start
                  RIGHTS write read
                  THREAD uartirq PRIORITY 1 ENTRY irq_entry ARG block CAPS notify:wait
                  THREAD service ENTRY uart::console_thread ARG block CAPS ep:wait notify:signal:doorbell)

foreach(_form IN ITEMS "" -intask)
  set(_system "systems/${KICKOS_BOARD}${_form}.yaml")
  if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_system}")
    continue()
  endif()
  string(REPLACE "-" "_" _t "uartwatch${_form}")
  add_executable(${_t} main.cc)
  kickos_link_class_backends(${_t} uart)
  kickos_app_system(${_t} COMPOSITION ${_system} LOCAL_DRIVERS)
  kickos_emit_image(${_t})
endforeach()
