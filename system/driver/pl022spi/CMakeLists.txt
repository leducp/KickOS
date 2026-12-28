# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The Arm PL022, on the QEMU MPS2 machines, the RP2040 and the RP2350. Two targets over one engine,
# as system/driver/mk64f/k64dspi/CMakeLists.txt explains: kickos_spi_pl022spi is the class for a task
# that drives the bus itself, and kickos_pl022spi the service, with its own copy of the engine under
# renamed symbols. A class symbol left out of the renames fails the link as a duplicate.
set(_spi_front "${PROJECT_SOURCE_DIR}/system/driver/front/spi_front.cc")
set(_regdir "arch/arm/chip/${KICKOS_CHIP}")
kickos_add_driver(spi_pl022spi SOURCES spi_pl022.cc ${_spi_front} REGDIR ${_regdir})

# LEVEL: SSPINTR stays up for as long as an enabled source does (RP2040 datasheet 4.4.2.7).
kickos_add_driver(pl022spi SOURCES pl022spi.cc spi_pl022.cc ${_spi_front} REGDIR ${_regdir}
                  WINDOWS regs CHIP_SELECTS LINES irq:level BLOCK none BARRIER none
                  POSTURE retain START pl022spi_start CLIENT kickos_spi_proxy SLOTS 4
                  RIGHTS transfer config
                  THREAD service ENTRY bus_thread ARG instance WINDOW regs CAPS ep:wait notify:wait irq:wait)
target_compile_definitions(kickos_pl022spi PRIVATE
  kos_spi_bus_open=pl022spi_bus_open
  kos_spi_bus_open_window=pl022spi_bus_open_window
  kos_spi_device_open=pl022spi_device_open
  kos_spi_transfer=pl022spi_transfer
  kos_spi_bus_close=pl022spi_bus_close)
if(KICKOS_CHIP_GPIO)
  foreach(_t IN ITEMS kickos_spi_pl022spi kickos_pl022spi)
    target_link_libraries(${_t} PUBLIC KickOS::kickos_gpio)
  endforeach()
endif()
