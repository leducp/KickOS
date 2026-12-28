# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The Synopsys DW_apb_ssi, on the CV1800B. REGDIR carries the chip's regs/dw_ssi.h and the board's generated
# board_devices.h.
#
# LEVEL: the block's one line stays up for as long as an enabled source does (RP2040 datasheet 4.10.7).
kickos_add_driver(dwssi SOURCES dwssi.cc spi_dw_ssi.cc "${PROJECT_SOURCE_DIR}/system/driver/front/spi_open.cc"
                  REGDIR "arch/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}"
                  WINDOWS regs CHIP_SELECTS LINES irq:level BLOCK none BARRIER none
                  POSTURE retain START dwssi_start BUS
                  RIGHTS transfer
                  THREAD service ENTRY bus_thread ARG instance WINDOW regs CAPS ep:wait hold:wait notify:wait irq:wait)
target_link_libraries(kickos_dwssi PUBLIC KickOS::kickos_gpio)
kickos_select_class_backend(spi KickOS::kickos_dwssi)
