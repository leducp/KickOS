# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The arena-ownership table and the block clear, over the REAL kernel/mem/ramown.cc. The include
# path and definitions come from the kernel target VERBATIM: the table must be sized by the
# KICKOS_SEAM_RAM_OWNERS the shipping build carries, or the exhaustion arm would witness a
# ceiling no board has. That build sets KICKOS_HAVE_MPU=1, where a grant commits the region's
# rounded extent. KICKOS_ARCH_ARENA_DCACHE, which no host arch sets,
# compiles the clear with its data-cache step, and block_clear.cc records the arch's
# maintenance in its place.
kickos_add_unit_test(NAME ram_owner
  SOURCES owner_table.cc
          block_clear.cc
          "${PROJECT_SOURCE_DIR}/tests/unit/common/region_seam.cc"
          "${PROJECT_SOURCE_DIR}/tests/unit/common/pools_seam.cc"
          "${PROJECT_SOURCE_DIR}/kernel/mem/ramown.cc"
  INCLUDES $<TARGET_PROPERTY:kickos_kernel,INCLUDE_DIRECTORIES>
           "${PROJECT_SOURCE_DIR}/tests/unit/common"
  DEFINITIONS $<TARGET_PROPERTY:kickos_kernel,COMPILE_DEFINITIONS> KICKOS_ARCH_ARENA_DCACHE=1)

# Each declaration's range, carved and filled through the same source over the real arena rule.
kickos_add_unit_test(NAME ram_range
  SOURCES task_range.cc
          "${PROJECT_SOURCE_DIR}/tests/unit/common/region_seam.cc"
          "${PROJECT_SOURCE_DIR}/tests/unit/common/pools_seam.cc"
          "${PROJECT_SOURCE_DIR}/kernel/mem/ramown.cc"
  INCLUDES $<TARGET_PROPERTY:kickos_kernel,INCLUDE_DIRECTORIES>
           "${PROJECT_SOURCE_DIR}/tests/unit/common" "${PROJECT_SOURCE_DIR}/arch/common"
  DEFINITIONS $<TARGET_PROPERTY:kickos_kernel,COMPILE_DEFINITIONS>)

# The same table at the three-instance posture owner_instances.h sets.
kickos_add_unit_test(NAME ram_owner_instances
  SOURCES owner_instances.cc owner_instances_shim.cc
          "${PROJECT_SOURCE_DIR}/tests/unit/common/region_seam.cc"
  INCLUDES $<TARGET_PROPERTY:kickos_kernel,INCLUDE_DIRECTORIES>
           "${PROJECT_SOURCE_DIR}/tests/unit/common"
  DEFINITIONS $<TARGET_PROPERTY:kickos_kernel,COMPILE_DEFINITIONS>)
