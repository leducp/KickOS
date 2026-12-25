# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Host arms for the physical frame allocator. It touches no hardware and no kernel state, so
# it is gated here rather than waiting for a board to boot, which matters because it is the
# largest new subsystem of the translation work and every later step builds on it.
#
# Takes the kernel target's include path and definitions verbatim, as ktime does: this TU
# compiles a kernel source, and a divergent config here would gate a different translation
# unit than the one that ships.
kickos_add_unit_test(NAME frame_alloc
  SOURCES frame_alloc.cc "${PROJECT_SOURCE_DIR}/kernel/mem/frame.cc"
  INCLUDES $<TARGET_PROPERTY:kickos_kernel,INCLUDE_DIRECTORIES>
  DEFINITIONS $<TARGET_PROPERTY:kickos_kernel,COMPILE_DEFINITIONS>)

# The kernel's own pool over that allocator, at the translating posture.
kickos_add_unit_test(NAME frame_pool
  SOURCES frame_pool.cc "${PROJECT_SOURCE_DIR}/tests/unit/common/kpanic_seam.cc"
          "${PROJECT_SOURCE_DIR}/kernel/mem/frame.cc"
          "${PROJECT_SOURCE_DIR}/kernel/mem/frame_pool.cc"
          "${PROJECT_SOURCE_DIR}/kernel/init/instance.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/tests/unit/common"
  POSTURE KICKOS_HAVE_ASPACE=1 KICKOS_ARCH_IRQ_WINDOW=1)
target_compile_options(frame_pool PRIVATE -ffunction-sections -fdata-sections)
target_link_options(frame_pool PRIVATE -Wl,--gc-sections)
