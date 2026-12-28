# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# What the archive of a chip's SPI driver carries beside its engine: the SPI class, whose calls reach
# the engine for a bus the calling task holds, and a service for one another task serves.
set(KICKOS_SPI_CLASS_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/front/spi_front.cc"
                             "${CMAKE_CURRENT_SOURCE_DIR}/front/spi_proxy.cc")

# The drivers of THIS build's chip, each an exported library a consumer links on top of the OS;
# they build UNPRIVILEGED. rp2040 and rp2350 share one directory, the same USB device and PL011 IP.
set(_chip_drivers "${KICKOS_CHIP}")
if(KICKOS_CHIP STREQUAL "rp2040" OR KICKOS_CHIP STREQUAL "rp2350")
  set(_chip_drivers rp2xxx)
endif()
if(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${_chip_drivers}")
  add_subdirectory(${_chip_drivers})
endif()

# The PL022's driver, one Arm block on several chips.
if(KICKOS_CHIP MATCHES "^(mps2|rp2040|rp2350)$")
  add_subdirectory(pl022spi)
endif()

# The SPI class of a chip with no SPI engine, for the buses its tasks serve.
kickos_class_backend(spi _spi)
if(NOT _spi)
  kickos_add_driver(spi SOURCES ${KICKOS_SPI_CLASS_SOURCES} front/spi_no_engine.cc
                    REGDIR "arch/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}")
  kickos_select_class_backend(spi KickOS::kickos_spi)
endif()

# The GPIO class, one body over what the chip file states under `gpio` and the chip's own
# <kickos/driver/gpio_port.h>. REGDIR is what puts the board's generated headers on its path.
if(KICKOS_CHIP_GPIO)
  kickos_add_driver(gpio SOURCES front/gpio_front.cc REGDIR "arch/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}")
  kickos_select_class_backend(gpio KickOS::kickos_gpio)
endif()
