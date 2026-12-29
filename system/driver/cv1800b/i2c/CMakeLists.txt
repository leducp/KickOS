# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# REGDIR carries the chip's regs/dw_i2c.h and the board's generated board_devices.h.
kickos_add_class_engines(i2c SOURCES ../../dw_i2c/dw_i2c.cc REGDIR arch/riscv/chip/cv1800b)
