# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The transmit-empty and receive interrupts of the board's packaged IRQ UART console driver,
# riding `uartirqwit`.

if(NOT TARGET uartirqwit)
  return()
endif()
kickos_qemu_machine("${KICKOS_BOARD}" _uartirq_env _uartirq_machine)
if(_uartirq_machine STREQUAL "")
  return()
endif()

# Bytes one driver pass moves before the emulated transmitter refuses (0: never refuses).
if(KICKOS_CHIP STREQUAL "virt_rv64")
  set(_uartirq_fifo 16)
elseif(KICKOS_CHIP STREQUAL "virt_arm64")
  set(_uartirq_fifo 0)
else()
  message(FATAL_ERROR "KickOS: uartirqwit is built for ${KICKOS_CHIP}, whose emulated UART "
                      "tests/integration/gates/uartirq.cmake does not describe")
endif()
kickos_add_qemu_test(NAME ${_tag}_uartirqwit TARGET uartirqwit
  SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_uartirq.sh"
  ARGS ${_uartirq_fifo})
# Serial: the wake counts are read across guest sleeps of 50 ms, and the guest clock tracks
# host time.
if(TEST ${_tag}_uartirqwit)
  set_tests_properties(${_tag}_uartirqwit PROPERTIES RUN_SERIAL TRUE)
endif()
