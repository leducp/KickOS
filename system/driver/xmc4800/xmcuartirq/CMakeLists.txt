# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# TX-ONLY: the engine has no receive path, so a read answers 0 bytes. RX needs CCR |= RIEN|AIEN
# plus a PSCR W1C of the receive flags before every re-arm, or the level re-asserts and storms SR1.
#
# EDGE, with no peripheral-side clear to pair with it: PSR.TBIF has no influence on interrupt
# generation and does not need clearing (RM 18.2.2.3 p.18-17).
#
# BAUD: the rate the boot console's divisor is the nearest to, so a client asking for it changes nothing.
kickos_add_uart_console(xmcuartirq BACKEND ../uart_usic.cc LINES irq:edge BAUD 115200 UP "IRQ TX" FIXED_RATE
                        REGDIR arch/arm/chip/xmc4800 CLASS kickos_class_xmc4800)
