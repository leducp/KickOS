# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The console UART driver. An image holds one raw UART class definition, so no second UART
# driver may be linked beside it.
kickos_add_driver(pl011uart SOURCES ../pl011uart/pl011uartirq.cc ../pl011uart/uart_pl011.cc
                          "${PROJECT_SOURCE_DIR}/system/driver/front/uart_front.cc"
                  REGDIR arch/arm64/chip/virt_arm64
                  WINDOWS regs LINES irq:level
                  BLOCK ${KICKOS_UART_BLOCK_SIZE} INIT block_init BARRIER 1 READY uart::KOS_UART_READY_OFFSET
                  POSTURE handover CONSOLE START pl011uart_console_start
                  RIGHTS write read control
                  THREAD pl011uartirq PRIORITY 1 ENTRY irq_entry ARG block WINDOW regs CAPS notify:wait irq:wait
                  THREAD service ENTRY uart::console_thread ARG block CAPS ep:wait notify:signal:doorbell)
