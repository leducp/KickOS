# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The transmit-empty and receive interrupts of the board's packaged IRQ UART console driver,
# riding `uartirqwit`. Above one kernel core its composition puts the driver on core 1, and the
# emulator must log every external interrupt there.

if(NOT TARGET uartirqwit)
  return()
endif()

set(_uartirq_hart 0)
if(KICKOS_KERNEL_CORES GREATER 1)
  set(_uartirq_hart 1)
endif()
kickos_add_qemu_test(NAME ${_tag}_uartirqwit TARGET uartirqwit
  SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_uartirq.sh" ARGS ${_uartirq_hart})
# Serial: the wake counts are read across guest sleeps of 50 ms, and the guest clock tracks
# host time.
if(TEST ${_tag}_uartirqwit)
  set_tests_properties(${_tag}_uartirqwit PROPERTIES RUN_SERIAL TRUE)
endif()
