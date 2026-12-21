# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# kickos_c6uart: the ESP32-C6 buffered userspace UART driver - a privileged one-shot
# bring-up plus two unprivileged threads on the <kickos/sys/uart_service.h> substrate.
# REGDIR carries regs/uart.h + irq.h + mmap.h, register facts only, no code. No class leaf:
# nothing here is shared with the kernel side.
#
# TWO SOURCES, and the split is the driver-model ruling: uart_c6.cc is the C6 backend of the
# raw UART class <kickos/driver/uart.h> and owns every register; c6uart.cc is the service
# composed on it. An image gets exactly one definition of that class, so a second esp32c6
# UART driver may not be linked beside this one.
#
# LEVEL: the UART source stays asserted until the driver clears the latch. The UART is the window
# the composition grants.
kickos_add_driver(c6uart SOURCES c6uart.cc uart_c6.cc ../../espuart/uart_esp.cc
                          "${PROJECT_SOURCE_DIR}/system/driver/front/uart_front.cc"
                  REGDIR arch/riscv/chip/esp32c6
                  WINDOWS regs LINES irq:level
                  BLOCK ${KICKOS_UART_BLOCK_SIZE} INIT block_init BARRIER 1 READY uart::KOS_UART_READY_OFFSET
                  POSTURE handover CONSOLE START c6uart_console_start
                  RIGHTS write read control
                  THREAD c6uartirq PRIORITY 1 ENTRY irq_entry ARG block WINDOW regs CAPS notify:wait irq:wait
                  THREAD service ENTRY uart::console_thread ARG block CAPS ep:wait notify:signal:doorbell)
