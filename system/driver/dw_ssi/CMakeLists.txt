# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The Synopsys DW_apb_ssi, on the CV1800B. REGDIR carries the chip's regs/dw_ssi.h.
kickos_add_class_engines(spi SOURCES spi_dw_ssi.cc REGDIR "arch/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}")
target_link_libraries(kickos_spi PUBLIC KickOS::kickos_gpio)
