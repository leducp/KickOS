# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The AMP partition's user share on a region board, over the REAL kernel/grant/grant.cc and
# kernel/mem/ramown.cc at an own-image node's posture with a share stated. No region board with
# a share has an emulator, so this is where the seat and the confinement exception run.
kickos_add_unit_test(NAME amp_share_admission
  SOURCES share_admission.cc "${PROJECT_SOURCE_DIR}/tests/unit/common/kpanic_seam.cc"
          "${PROJECT_SOURCE_DIR}/kernel/grant/grant.cc"
          "${PROJECT_SOURCE_DIR}/kernel/mem/ramown.cc"
          "${PROJECT_SOURCE_DIR}/tests/unit/common/region_seam.cc"
          "${PROJECT_SOURCE_DIR}/tests/unit/common/pools_seam.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/tests/unit/common"
  POSTURE KICKOS_AMP_OWN_IMAGE=1
          KICKOS_AMP_USER_SHARE_ADDR=0x2007C000
          KICKOS_AMP_USER_SHARE_SIZE=0x4000)

# A caller-named thread stack over the share on a region board, over the REAL
# kernel/thread/thread.cc and the grant and ownership rules it asks.
kickos_add_unit_test(NAME amp_share_stack
  SOURCES share_stack.cc "${PROJECT_SOURCE_DIR}/tests/unit/common/kpanic_seam.cc"
          "${PROJECT_SOURCE_DIR}/kernel/thread/thread.cc"
          "${PROJECT_SOURCE_DIR}/kernel/grant/grant.cc"
          "${PROJECT_SOURCE_DIR}/kernel/mem/ramown.cc"
          "${PROJECT_SOURCE_DIR}/kernel/init/instance.cc"
          "${PROJECT_SOURCE_DIR}/tests/unit/common/region_seam.cc"
          "${PROJECT_SOURCE_DIR}/tests/unit/common/pools_seam.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/tests/unit/common"
  POSTURE KICKOS_AMP_OWN_IMAGE=1
          KICKOS_AMP_USER_SHARE_ADDR=0x2007C000
          KICKOS_AMP_USER_SHARE_SIZE=0x4000)
target_compile_options(amp_share_stack PRIVATE -ffunction-sections -fdata-sections)
target_link_options(amp_share_stack PRIVATE -Wl,--gc-sections)

# The translating board's admission of a window over the share its holder reserves, over the REAL
# kernel/amp/ampshare.cc, kernel/grant/grant.cc and kernel/mem/vrange.cc. The share's holder is
# the init, which no image arm can be.
kickos_add_unit_test(NAME amp_share_window
  SOURCES share_window.cc "${PROJECT_SOURCE_DIR}/tests/unit/common/kpanic_seam.cc"
          "${PROJECT_SOURCE_DIR}/kernel/amp/ampshare.cc"
          "${PROJECT_SOURCE_DIR}/kernel/grant/grant.cc"
          "${PROJECT_SOURCE_DIR}/kernel/mem/vrange.cc"
          "${PROJECT_SOURCE_DIR}/kernel/init/instance.cc"
  POSTURE KICKOS_HAVE_ASPACE=1 KICKOS_ARCH_IRQ_WINDOW=1
          KICKOS_AMP_OWN_IMAGE=1
          KICKOS_AMP_NODES=2
          KICKOS_AMP_NODE_ID=0
          KICKOS_AMP_PARTITION_BASE=0x40000000
          KICKOS_AMP_SLICES_SIZE=0x200000
          KICKOS_AMP_SHARED_SIZE=0x20000
          KICKOS_AMP_USER_SHARE_ADDR=0x40210000
          KICKOS_AMP_USER_SHARE_SIZE=0x10000)
target_compile_options(amp_share_window PRIVATE -ffunction-sections -fdata-sections)
target_link_options(amp_share_window PRIVATE -Wl,--gc-sections)

# A word in the share refused by every route a translating space maps it, over the REAL
# kernel/syscall/word.cc and the write predicate in kernel/syscall/syscall_mem.cc. Linked with
# --gc-sections: only what word_ref reaches needs a seam.
kickos_add_unit_test(NAME amp_share_word
  SOURCES share_word.cc "${PROJECT_SOURCE_DIR}/tests/unit/common/kpanic_seam.cc"
          "${PROJECT_SOURCE_DIR}/kernel/syscall/word.cc"
          "${PROJECT_SOURCE_DIR}/kernel/syscall/syscall_mem.cc"
          "${PROJECT_SOURCE_DIR}/kernel/amp/ampshare.cc"
          "${PROJECT_SOURCE_DIR}/kernel/mem/vrange.cc"
          "${PROJECT_SOURCE_DIR}/kernel/init/instance.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/kernel/syscall"
  POSTURE KICKOS_HAVE_ASPACE=1
          KICKOS_AMP_OWN_IMAGE=1
          KICKOS_AMP_NODES=2
          KICKOS_AMP_NODE_ID=0
          KICKOS_AMP_PARTITION_BASE=0x40000000
          KICKOS_AMP_SLICES_SIZE=0x200000
          KICKOS_AMP_SHARED_SIZE=0x20000
          KICKOS_AMP_USER_SHARE_ADDR=0x40210000
          KICKOS_AMP_USER_SHARE_SIZE=0x10000
          KICKOS_ARCH_ALIAS_DCACHE=1 KICKOS_ARCH_IRQ_WINDOW=1)
target_compile_options(amp_share_word PRIVATE -ffunction-sections -fdata-sections)
target_link_options(amp_share_word PRIVATE -Wl,--gc-sections)

# The share's one memory type in each backend's real type rule. The rule's TU is linked with
# --gc-sections: only the rule's own callees need a seam.
kickos_add_unit_test(NAME amp_share_type_aspace TEST_PREFIX aspace_
  SOURCES share_type.cc
          "${PROJECT_SOURCE_DIR}/kernel/mem/aspace.cc"
          "${PROJECT_SOURCE_DIR}/kernel/mem/vrange.cc"
          "${PROJECT_SOURCE_DIR}/kernel/init/instance.cc"
  POSTURE KICKOS_HAVE_ASPACE=1 KICKOS_ARCH_IRQ_WINDOW=1
          KICKOS_AMP_OWN_IMAGE=1
          KICKOS_AMP_NODES=2
          KICKOS_AMP_NODE_ID=0
          KICKOS_AMP_PARTITION_BASE=0x40000000
          KICKOS_AMP_SLICES_SIZE=0x200000
          KICKOS_AMP_SHARED_SIZE=0x20000
          KICKOS_AMP_USER_SHARE_ADDR=0x40210000
          KICKOS_AMP_USER_SHARE_SIZE=0x10000
          KICKOS_AMP_USER_SHARE_UNCACHED=1)
kickos_add_unit_test(NAME amp_share_type_aspace_cached TEST_PREFIX cached_
  SOURCES share_type.cc
          "${PROJECT_SOURCE_DIR}/kernel/mem/aspace.cc"
          "${PROJECT_SOURCE_DIR}/kernel/mem/vrange.cc"
          "${PROJECT_SOURCE_DIR}/kernel/init/instance.cc"
  POSTURE KICKOS_HAVE_ASPACE=1 KICKOS_ARCH_IRQ_WINDOW=1
          KICKOS_AMP_OWN_IMAGE=1
          KICKOS_AMP_NODES=2
          KICKOS_AMP_NODE_ID=0
          KICKOS_AMP_PARTITION_BASE=0x40000000
          KICKOS_AMP_SLICES_SIZE=0x200000
          KICKOS_AMP_SHARED_SIZE=0x20000
          KICKOS_AMP_USER_SHARE_ADDR=0x40210000
          KICKOS_AMP_USER_SHARE_SIZE=0x10000)
kickos_add_unit_test(NAME amp_share_type_region TEST_PREFIX region_
  SOURCES share_type.cc
          "${PROJECT_SOURCE_DIR}/kernel/thread/thread.cc"
          "${PROJECT_SOURCE_DIR}/kernel/init/instance.cc"
  POSTURE KICKOS_AMP_OWN_IMAGE=1
          KICKOS_AMP_USER_SHARE_ADDR=0x2007C000
          KICKOS_AMP_USER_SHARE_SIZE=0x4000)
foreach(_kickos_share_type amp_share_type_aspace amp_share_type_aspace_cached amp_share_type_region)
  target_compile_options(${_kickos_share_type} PRIVATE -ffunction-sections -fdata-sections)
  target_link_options(${_kickos_share_type} PRIVATE -Wl,--gc-sections)
endforeach()
set_source_files_properties("${PROJECT_SOURCE_DIR}/kernel/thread/thread.cc" PROPERTIES
  COMPILE_OPTIONS "-ffreestanding;-fno-exceptions;-fno-rtti;-fno-threadsafe-statics")
