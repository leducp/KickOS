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

# The devices' DMA blocks carved with the ranges, against the composition tool's placement.
set(_ro_carve "${CMAKE_CURRENT_BINARY_DIR}/carve_table.h")
file(GLOB _ro_tool CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/tools/compose/kickos_compose/*.py")
add_custom_command(
  OUTPUT "${_ro_carve}"
  COMMAND "${CMAKE_COMMAND}" -DSOURCE=${PROJECT_SOURCE_DIR}
          -DSTATE=${CMAKE_CURRENT_BINARY_DIR}/compose
          "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/emit_carve.py"
          "-DFIXTURES=${_ro_carve}"
          -P "${PROJECT_SOURCE_DIR}/tests/unit/grantlookup/emit_fixture.cmake"
  DEPENDS "${PROJECT_SOURCE_DIR}/tests/unit/grantlookup/emit_fixture.cmake"
          "${CMAKE_CURRENT_SOURCE_DIR}/emit_carve.py" ${_ro_tool}
          "${PROJECT_SOURCE_DIR}/tools/compose/pyproject.toml"
          "${PROJECT_SOURCE_DIR}/tools/compose/uv.lock"
  COMMENT "Placing seeded task ranges and DMA blocks with the composition tool"
  VERBATIM)
kickos_add_unit_test(NAME dma_carve
  SOURCES dma_carve.cc "${_ro_carve}"
          "${PROJECT_SOURCE_DIR}/tests/unit/common/region_seam.cc"
          "${PROJECT_SOURCE_DIR}/tests/unit/common/pools_seam.cc"
          "${PROJECT_SOURCE_DIR}/kernel/mem/dma.cc"
          "${PROJECT_SOURCE_DIR}/kernel/mem/ramown.cc"
  INCLUDES "${CMAKE_CURRENT_BINARY_DIR}" $<TARGET_PROPERTY:kickos_kernel,INCLUDE_DIRECTORIES>
           "${PROJECT_SOURCE_DIR}/tests/unit/common" "${PROJECT_SOURCE_DIR}/arch/common"
  DEFINITIONS $<TARGET_PROPERTY:kickos_kernel,COMPILE_DEFINITIONS> KICKOS_HAVE_DMA=1 KICKOS_SEAM_DMA_OWN=1)
