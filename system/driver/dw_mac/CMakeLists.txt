# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The Ethernet class over the Synopsys DesignWare 10/100/1000 MAC. REGDIR carries the chip's regs/dw_mac.h and the
# board's generated board_devices.h.
kickos_add_class_engines(eth SOURCES eth_dw_mac.cc "${PROJECT_SOURCE_DIR}/system/driver/front/eth_phy.cc"
                         REGDIR "arch/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}")
