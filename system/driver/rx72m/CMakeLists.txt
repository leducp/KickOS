# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# ERI, a group-interrupt source, is a line to take beside TXI and RXI: a frame in error raises it
# alone, no RXI, and stops reception until the engine's read() has cleared the error flags (UM
# sec.42.3.9 p.2241). TEI is not: the engine's drained() reads TEND.
kickos_add_class_engines(uart SOURCES uart_sci.cc REGDIR arch/rx/chip/rx72m)
add_subdirectory(i2c)
