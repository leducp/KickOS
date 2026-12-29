# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The refusals of a system target, each built out of tree against the installed package
# (tests/integration/check_system_link.sh).
set(_system_link_arms "")
# An arm that links runs over each chip's linker script, enforcing, flat and as an AMP node: the
# sections a script places are its own, and the other variants change a size in it or, on rv64,
# add the boot code of the other cores. A sim package has no cross toolchain file to link with.
if(NOT KICKOS_ARCH STREQUAL "sim" AND KICKOS_CONFIG_VARIANT MATCHES "^(base|flat|amp.*)$")
  list(APPEND _system_link_arms none two noheap capture)
  # The thread-local share of a stack is checked where SP is not masked and a thread-local object
  # costs a block.
  if(KICKOS_TLS AND NOT KICKOS_TLS_FROM_SP)
    list(APPEND _system_link_arms stack)
  endif()
  # The arena is checked where the board places its stacks in one region arena by the pow2 rule
  # the arm sizes its stack by.
  if(NOT KICKOS_HAVE_ASPACE AND NOT KICKOS_TLS_FROM_SP AND KICKOS_CHIP_REGION_POW2
     AND KICKOS_CHIP_REGION_GRANULE)
    list(APPEND _system_link_arms arena)
  endif()
  # The heap is checked where it is an enforcing window's pad.
  if(KICKOS_HAVE_MPU AND NOT KICKOS_HAVE_ASPACE)
    list(APPEND _system_link_arms heap)
  endif()
endif()
# An arm that stops at configure reads the package and the toolchain file, never a linker script:
# it runs on one board of each toolchain.
set(_configure_boards qemu qemu-arm64 qemu-riscv qemu-x86_64 esp32-wroom rx72m)
if(KICKOS_BOARD IN_LIST _configure_boards AND KICKOS_CONFIG_VARIANT STREQUAL "base")
  list(APPEND _system_link_arms program refused notool nocc rerun)
  if(TARGET KickOS::program_uart)
    list(APPEND _system_link_arms library)
  endif()
endif()
foreach(_arm IN LISTS _system_link_arms)
  add_test(NAME ${_tag}_system_link_${_arm}
    COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_system_link.sh"
            "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}" "${CMAKE_COMMAND}" ${_arm})
  kickos_host_gate(${_tag}_system_link_${_arm} TIMEOUT 300)
endforeach()
