# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The transmit-empty and receive interrupts of the board's packaged IRQ UART console driver,
# riding `uartirqwit`. Above one kernel core its composition puts the driver on core 1, and the
# emulator must show the console's interrupt taken there.

if(NOT TARGET uartirqwit)
  return()
endif()

set(_uartirq_hart 0)
if(KICKOS_KERNEL_CORES GREATER 1)
  set(_uartirq_hart 1)
endif()
# Bytes one driver pass moves before the emulated transmitter refuses (0: never refuses), then
# how the emulator shows the core that took the interrupt: trap log (plic) or GIC trace (gic).
if(KICKOS_CHIP STREQUAL "virt_rv64")
  set(_uartirq_model 16 plic)
elseif(KICKOS_CHIP STREQUAL "virt_arm64")
  # QEMU virt's first PL011 is SPI 1.
  set(_uartirq_model 0 gic 33)
else()
  message(FATAL_ERROR "KickOS: uartirqwit is built for ${KICKOS_CHIP}, whose emulated UART "
                      "tests/integration/gates/uartirq.cmake does not describe")
endif()
kickos_add_qemu_test(NAME ${_tag}_uartirqwit TARGET uartirqwit
  SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_uartirq.sh"
  ARGS ${_uartirq_hart} ${_uartirq_model})
# Serial: the wake counts are read across guest sleeps of 50 ms, and the guest clock tracks
# host time.
if(TEST ${_tag}_uartirqwit)
  set_tests_properties(${_tag}_uartirqwit PROPERTIES RUN_SERIAL TRUE)
endif()
