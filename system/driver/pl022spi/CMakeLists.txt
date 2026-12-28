# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The Arm PL022, on the QEMU MPS2 machines, the RP2040 and the RP2350.
#
# LEVEL: SSPINTR stays up for as long as an enabled source does (RP2040 datasheet 4.4.2.7).
kickos_add_driver(pl022spi SOURCES pl022spi.cc spi_pl022.cc "${PROJECT_SOURCE_DIR}/system/driver/front/spi_open.cc"
                  REGDIR "arch/arm/chip/${KICKOS_CHIP}"
                  WINDOWS regs CHIP_SELECTS LINES irq:level BLOCK none BARRIER none
                  POSTURE retain START pl022spi_start SLOTS 4
                  RIGHTS transfer config
                  THREAD service ENTRY bus_thread ARG instance WINDOW regs CAPS ep:wait notify:wait irq:wait)
if(KICKOS_CHIP_GPIO)
  target_link_libraries(kickos_pl022spi PUBLIC KickOS::kickos_gpio)
endif()
kickos_select_class_backend(spi KickOS::kickos_pl022spi)
