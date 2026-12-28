# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# LEVEL: the core's line is the OR of sources cleared in its registers (XMC4700/XMC4800 reference manual,
# Figure 17-71). The handover blinds the kernel console, UART0, another peripheral. The ready latch does
# not wait for the enumeration, or a boot would depend on a cable.
kickos_add_driver(dwusb SOURCES ../../dw_otg/dwusb.cc ../../dw_otg/dw_otg.cc REGDIR arch/riscv/chip/cv1800b
                  DEVICE /raw/usb0 WINDOWS regs LINES irq:level
                  BLOCK ${KICKOS_DWUSB_BLOCK_SIZE} INIT block_init BARRIER 1 READY usb::KOS_USB_READY_OFFSET
                  POSTURE handover CONSOLE USB_DEVICE EVENTS START dwusb_console_start
                  RIGHTS write read control
                  THREAD dwusbirq PRIORITY 1 ENTRY dwusb_irq_thread ARG block WINDOW regs CAPS notify:wait irq:wait
                  THREAD service ENTRY dwusb_service_thread ARG block CAPS ep:wait notify:signal:doorbell)
