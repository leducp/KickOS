# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The DSPI RX-FIFO fill-level read is shared register logic, hence the kickos_class_mk64f leaf.
#
# No DEVICE: spi_dspi.cc drives whichever of DSPI0/1/2 its window is. No line: the pump polls its FIFOs.
# The window grant is inert on coarse-AIPS for the peripheral itself, but it is what authorises the
# driver's kos_periph_enable. The open muxes the bus's pins, which the task holds with DSPI's window.
# CHIP_SELECTS: it holds the GPIO port of each chip select the board file wires to that DSPI.
kickos_add_driver(k64dspi SOURCES k64dspi.cc spi_dspi.cc "${PROJECT_SOURCE_DIR}/system/driver/front/spi_open.cc"
                  CLASS kickos_class_mk64f REGDIR arch/arm/chip/mk64f
                  WINDOWS regs CHIP_SELECTS BLOCK none BARRIER none
                  POSTURE retain START k64dspi_spi_start SLOTS 4
                  RIGHTS transfer config
                  THREAD service ENTRY bus_thread ARG instance WINDOW regs CAPS ep:wait)
target_link_libraries(kickos_k64dspi PUBLIC KickOS::kickos_gpio)
kickos_select_class_backend(spi KickOS::kickos_k64dspi)
