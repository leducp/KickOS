# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Packaged drivers the driver witnesses compose: four
# with no window and no line, one of them settling before its first receive, testpl011, a console
# driver over a PL011's window that only the console restart witness on QEMU `virt` composes,
# testline, whose window and lines only the line witness on QEMU `virt` binds and whose raiser holds line 0
# for SIGNAL alone, testtwin, which one task of the twin witness there runs twice, and testusic,
# a console driver over an XMC4800 USIC channel that scrambles it on request, which only
# conreclaim composes. Built under KICKOS_TEST_DRIVERS alone, which only a witness preset or an
# operator's configure sets: tests/integration/check_test_drivers_absent.sh holds every other
# package to none.

kickos_add_driver(testexits SOURCES testexits.cc BLOCK none BARRIER none POSTURE retain START testexits_start
                  THREAD service ENTRY service CAPS ep:wait)

kickos_add_driver(testlate SOURCES testlate.cc BLOCK none BARRIER none POSTURE retain START testlate_start
                  THREAD service ENTRY service CAPS ep:wait)

kickos_add_driver(testtraps SOURCES testtraps.cc BLOCK none BARRIER none POSTURE retain START testtraps_start
                  THREAD entry ENTRY entry
                  THREAD worker ENTRY worker CAPS ep:wait)

kickos_add_driver(testfails SOURCES testfails.cc BLOCK none BARRIER none POSTURE retain
                  START testfails_start
                  THREAD service ENTRY service CAPS ep:wait)

# Bound to a window and lines virt_arm64's chip file names, as no other emulated chip's does.
if(KICKOS_CHIP STREQUAL "virt_arm64")
  kickos_add_driver(testpl011 SOURCES testpl011.cc WINDOWS regs BLOCK none BARRIER none
                    POSTURE handover CONSOLE START testpl011_start RIGHTS write
                    THREAD service ENTRY service WINDOW regs CAPS ep:wait)

  # Its lines are levels, which only a thread that holds a window may wait on.
  kickos_add_driver(testline SOURCES testline.cc WINDOWS regs LINES routed:level held:level
                    BLOCK none BARRIER none POSTURE retain START testline_start
                    THREAD irq PRIORITY 1 ENTRY irq ARG instance WINDOW regs
                           CAPS notify:wait routed:wait held:wait
                    THREAD service ENTRY service CAPS ep:wait
                    THREAD raiser ENTRY raiser CAPS routed:signal)

  kickos_add_driver(testtwin SOURCES testtwin.cc WINDOWS regs LINES irq:level
                    BLOCK none BARRIER none POSTURE retain START testtwin_start
                    THREAD service ENTRY service ARG instance WINDOW regs CAPS ep:wait notify:wait irq:wait)
endif()

# The USIC engine uart_usic.cc is the UART class of the chip too, so an image links one of the two.
if(KICKOS_CHIP STREQUAL "xmc4800")
  kickos_add_driver(testusic SOURCES testusic.cc "${PROJECT_SOURCE_DIR}/system/driver/xmc4800/uart_usic.cc"
                    CLASS kickos_class_xmc4800 REGDIR arch/arm/chip/xmc4800
                    WINDOWS regs BLOCK none BARRIER none POSTURE handover CONSOLE START testusic_start RIGHTS write
                    THREAD service ENTRY service ARG instance WINDOW regs CAPS ep:wait)
endif()
