# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

kickos_add_class_engines(uart SOURCES ../ns16550/uart_ns16550.cc REGDIR arch/riscv/chip/cv1800b)
# The controller of the usbcon program (system/service/usbcon): the folder of its usbcon_engine.h, then its
# sources.
set_property(GLOBAL PROPERTY KICKOS_USBCON_ENGINE "${CMAKE_CURRENT_SOURCE_DIR}"
             "${CMAKE_CURRENT_SOURCE_DIR}/../dw_otg/dw_otg.cc")
add_subdirectory(i2c)
