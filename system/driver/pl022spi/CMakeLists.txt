# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The Arm PL022, on the QEMU MPS2 machines, the RP2040 and the RP2350.
kickos_add_class_engines(spi SOURCES spi_pl022.cc REGDIR "arch/arm/chip/${KICKOS_CHIP}")
if(KICKOS_CHIP_GPIO)
  target_link_libraries(kickos_spi PUBLIC KickOS::kickos_gpio)
endif()
