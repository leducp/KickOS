# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# REGDIR carries the chip's regs/riic.h and the board's generated board_devices.h.
kickos_add_class_engines(i2c SOURCES riic.cc REGDIR arch/rx/chip/rx72m)
