# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The drivers of THIS build's chip, each an exported library a consumer links on top of the OS;
# they build UNPRIVILEGED. rp2040 and rp2350 share one directory, the same USB device and PL011 IP.
set(_chip_drivers "${KICKOS_CHIP}")
if(KICKOS_CHIP STREQUAL "rp2040" OR KICKOS_CHIP STREQUAL "rp2350")
  set(_chip_drivers rp2xxx)
endif()
if(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${_chip_drivers}")
  add_subdirectory(${_chip_drivers})
endif()

# The PL022's engine, one Arm block on several chips.
if(KICKOS_CHIP MATCHES "^(mps2|rp2040|rp2350)$")
  add_subdirectory(pl022spi)
endif()

# The Synopsys DW_apb_ssi's engine.
if(KICKOS_CHIP STREQUAL "cv1800b")
  add_subdirectory(dw_ssi)
endif()

# NXP's ENET, one block on several chips.
if(KICKOS_CHIP MATCHES "^(imx8mp|mk64f)$")
  add_subdirectory(enet)
endif()

# The Synopsys DesignWare MAC with its own DMA.
if(KICKOS_CHIP MATCHES "^(xmc4800|cv1800b)$")
  add_subdirectory(dw_mac)
endif()

# The GPIO class, one body over what the chip file states under `gpio` and the chip's own
# <kickos/driver/gpio_port.h>. REGDIR is what puts the board's generated headers on its path.
if(KICKOS_CHIP_GPIO)
  kickos_add_driver(gpio SOURCES front/gpio_front.cc REGDIR "arch/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}")
  kickos_select_class_backend(gpio KickOS::kickos_gpio)
endif()
