# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A client that waits on what it watches, over a UART driver with no hardware
# (tests/integration/check_uartwatch.sh).
kickos_add_driver(loopuart SOURCES loopuart.cc LOCAL
                  BLOCK ${KICKOS_UART_BLOCK_SIZE} INIT block_init
                  BARRIER 1 READY uart::KOS_UART_READY_OFFSET POSTURE retain EVENTS START loopuart_start
                  RIGHTS write read
                  THREAD uartirq PRIORITY 1 ENTRY irq_entry ARG block CAPS notify:wait
                  THREAD service ENTRY uart::console_thread ARG block CAPS ep:wait notify:signal:doorbell)

# The knob of tests/integration/check_sim_drvready.sh: `late`, the IRQ thread sets its readiness
# latch well after the receiver waits on it, or `wedge`, the first instance never sets it.
if("${KICKOS_LOOPUART_READY}" STREQUAL "late")
  target_compile_definitions(kickos_loopuart PRIVATE KICKOS_LOOPUART_READY_LATE=1)
elseif("${KICKOS_LOOPUART_READY}" STREQUAL "wedge")
  target_compile_definitions(kickos_loopuart PRIVATE KICKOS_LOOPUART_READY_WEDGE=1)
elseif(NOT "${KICKOS_LOOPUART_READY}" STREQUAL "")
  message(FATAL_ERROR "KICKOS_LOOPUART_READY is '${KICKOS_LOOPUART_READY}', not late or wedge")
endif()

add_executable(uartwatch main.cc)
if("${KICKOS_LOOPUART_READY}" STREQUAL "wedge")
  target_compile_definitions(uartwatch PRIVATE UARTWATCH_DEATHS=1)
endif()
kickos_app_system(uartwatch COMPOSITION systems/${KICKOS_BOARD}.yaml LOCAL_DRIVERS)
kickos_emit_image(uartwatch)
