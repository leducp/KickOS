# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# REGDIR carries regs/usic.h (the shared USIC offset + bit-field header): definitions only, no
# code. No class leaf: the SSC engine needs no shared register-logic object.
#
# EDGE: the engine W1Cs the receive flags before it acks.
kickos_add_driver(xmcssc SOURCES xmcssc.cc spi_usic.cc "${PROJECT_SOURCE_DIR}/system/driver/front/spi_open.cc"
                  REGDIR arch/arm/chip/xmc4800
                  WINDOWS regs LINES irq:edge BLOCK none BARRIER none
                  POSTURE retain START xmc_spi0_start SLOTS 4
                  RIGHTS transfer config
                  THREAD service ENTRY bus_thread ARG instance WINDOW regs CAPS ep:wait notify:wait irq:wait)
kickos_select_class_backend(spi KickOS::kickos_xmcssc)
