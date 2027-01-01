# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The calls of user/src/syscall_stubs.cc that answer a value, over a scripted trap, with the calls
# of a translating board and of an AMP node among them. Linked with --gc-sections: kos_thread_exit's own
# callees need no seam.
kickos_add_unit_test(NAME value_calls
  SOURCES value_calls.cc "${PROJECT_SOURCE_DIR}/user/src/syscall_stubs.cc"
  POSTURE KICKOS_HAVE_ASPACE=1 KICKOS_AMP_NODE=1)
target_compile_options(value_calls PRIVATE -ffunction-sections -fdata-sections)
target_link_options(value_calls PRIVATE -Wl,--gc-sections)
