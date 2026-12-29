# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The Ethernet class over NXP's ENET. REGDIR carries the chip's regs/enet.h and the board's generated
# board_devices.h.
kickos_add_class_engines(eth SOURCES eth_enet.cc "${PROJECT_SOURCE_DIR}/system/driver/front/eth_phy.cc"
                         REGDIR "arch/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}")
