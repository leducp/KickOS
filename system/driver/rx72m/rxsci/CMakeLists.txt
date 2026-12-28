# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# TXI and RXI are EDGE: a raise taken while a line is masked latches and redelivers on the rearm.
# ERI, a group-interrupt source, is LEVEL and is claimed because a frame in error raises it alone,
# no RXI, and stops reception until the engine's read() has cleared the error flags (UM sec.42.3.9
# p.2241). TEI, LEVEL too, is not claimed: the engine's flush() polls TEND.
kickos_add_uart_console(rxsci BACKEND ../uart_sci.cc LINES txi:edge rxi:edge eri:level
                        UP "IRQ TX/RX" REGDIR arch/rx/chip/rx72m)
