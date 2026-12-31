# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Several tasks sharing one served SPI bus, and what a transaction on it survives.

if(TARGET spishare)
  kickos_add_qemu_test(TARGET spishare SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_spishare.sh")
endif()
if(TARGET spihold)
  set(_arms_judge "${PROJECT_SOURCE_DIR}/tests/integration/check_app_arms.sh")
  if(KICKOS_ARCH STREQUAL "sim")
    add_test(NAME sim_spihold COMMAND "${_arms_judge}" "$<TARGET_FILE:spihold>" spihold 141 "failed to start")
    kickos_boot_timeout(sim_spihold "${_arms_judge}")
  endif()
  # Its verdicts are times, and on the host's clock a busy host spends a whole deadline between two of them.
  # On the emulator's own, the firmware of x86_64 does not boot, a riscv core that waits for another in a
  # loop keeps the only thread the cores share, and a node whose image is absent faults without end, so the
  # emulator never skips an idle time.
  set(_own_clock QEMU_ARGS -icount shift=4,sleep=off)
  if(KICKOS_ARCH STREQUAL "x86_64" OR KICKOS_AMP_NODE
     OR (KICKOS_ARCH MATCHES "^rv" AND KICKOS_NUM_CORES GREATER 1))
    set(_own_clock)
  endif()
  kickos_add_qemu_test(TARGET spihold SCRIPT "${_arms_judge}" ARGS spihold 141 "failed to start"
                       ${_own_clock})
endif()
