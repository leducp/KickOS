# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# kickos_ns16550irq: the QEMU virt RV64 NS16550A IRQ-driven buffered UART console driver (two
# unprivileged threads over the shared <kickos/sys/uart_service.h> substrate, plus a one-shot
# handover bring-up; see <kickos/driver/ns16550irq.h>).
#
# An image gets exactly one definition of the UART class.
#
# LEVEL: the PLIC source stays asserted until the driver has drained the receiver and disarmed
# or fed the transmitter.
kickos_add_driver(ns16550irq SOURCES ns16550irq.cc ../../ns16550/uart_ns16550.cc
                          "${PROJECT_SOURCE_DIR}/system/driver/front/uart_front.cc"
                  REGDIR arch/riscv/chip/virt_rv64
                  WINDOWS regs LINES irq:level
                  BLOCK ${KICKOS_UART_BLOCK_SIZE} INIT block_init BARRIER 1
                  READY uart::KOS_UART_READY_OFFSET
                  POSTURE handover CONSOLE START ns16550irq_console_start
                  RIGHTS write read control
                  THREAD ns16550irq PRIORITY 1 ENTRY irq_entry ARG block WINDOW regs
                         CAPS notify:wait irq:wait
                  THREAD service ENTRY uart::console_thread ARG block
                         CAPS ep:wait notify:signal:doorbell)

target_include_directories(kickos_ns16550irq PRIVATE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../../ns16550>")
