# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Included into arch/CMakeLists.txt's scope: source paths are relative to arch/, and the list
# order is the archive's member order.

# RISC-V RV64IMAC (QEMU virt). Above one kernel core arch_rv64imac.cc defines
# arch_irq_line_core and arch_irq_route, so their defaults leave the list.
set(_rv64_defaults ${KICKOS_SEAM_DEFAULTS_COMMON})
if(KICKOS_KERNEL_CORES GREATER 1)
  list(REMOVE_ITEM _rv64_defaults
    common/arch_irq_line_core_default.cc
    ${KICKOS_SEAM_DEFAULTS_DIR}/arch_irq_route_default.cc)
endif()

set(KICKOS_ARCH_SOURCES
  riscv/rv64imac/arch_rv64imac.cc
  common/arch_mpu_none.cc
  riscv/rv64imac/aspace_rv64imac.cc
  riscv/rv64imac/klock_rv64imac.cc
  common/doorbell_protocol.cc
  riscv/rv64imac/libgcc_rv64imac.cc
  riscv/rv64imac/switch.S
  riscv/rv64imac/trap.S
  common/arch_ram_common.cc
  common/startup_ranges.cc
  ${_rv64_defaults}
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_rv_hw_init_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_rv_hw_mask_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_rv_hw_take_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_rv_hw_unmask_default.cc)
# What the node's locked PMP entries open, asked of each device window.
if(KICKOS_AMP_NODE AND KICKOS_AMP_OWN_IMAGE)
  list(APPEND KICKOS_ARCH_SOURCES riscv/rv64imac/node_gate_rv64imac.cc)
endif()
