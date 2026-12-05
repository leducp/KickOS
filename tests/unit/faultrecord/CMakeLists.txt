# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The fault record's PC line over the real kernel/init/fault.cc.
kickos_add_unit_test(NAME fault_record_pc SOURCES fault_record.cc
  LIBRARIES kickos_kseam)
# The same above one core, where the stub can run on another core than its fault.
kickos_add_kseam(kickos_kseam_fault_smp
  POSTURE KICKOS_NUM_CORES=2 KICKOS_KERNEL_CORES=2 KICKOS_MULTICORE_MODEL_SHARED=1)
kickos_add_unit_test(NAME fault_record_pc_smp TEST_PREFIX smp_ SOURCES fault_record.cc
  LIBRARIES kickos_kseam_fault_smp)
