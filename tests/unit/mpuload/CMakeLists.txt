# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The PMSAv7 backend's own translation unit, compiled for the host, with the register window and
# the barriers coming from arm_regs_seam.cc (KICKOS_ARM_REGS_FROM_SEAM).
kickos_add_kernel_host_lib(kickos_arm_mpu_pmsav7_host
  SOURCES "${PROJECT_SOURCE_DIR}/arch/arm/common/arch_arm_mpu_pmsav7.cc" arm_regs_seam.cc
  INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/arch/arm/common"
  POSTURE KICKOS_HAVE_MPU=1 KICKOS_NUM_CORES=1 KICKOS_ARM_MPU_NONE=0
          KICKOS_ARM_MPU_PMSAV7=1 KICKOS_ARM_MPU_PMSAV8=2 KICKOS_ARM_MPU_SYSMPU=3
          KICKOS_ARM_MPU=1 KICKOS_ARM_REGS_FROM_SEAM=1)
# BEFORE: the sim carries an arch/sim/include/kickos/arch/mpu_encoded.h of its own, and the
# backend must see the v7-M one or it compiles against a struct with no descriptor words in it.
target_include_directories(kickos_arm_mpu_pmsav7_host BEFORE PUBLIC
  "${PROJECT_SOURCE_DIR}/arch/arm/armv7m/include")

kickos_add_unit_test(NAME mpu_load SOURCES mpu_load.cc
  LIBRARIES kickos_arm_mpu_pmsav7_host)
