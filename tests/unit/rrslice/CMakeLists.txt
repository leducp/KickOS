# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# What a round-robin slice is charged and who runs when it ends, taken on the host fixture.
# The seating cost is charged in arch_mpu_apply, which a posture without an MPU never calls.
kickos_add_kseam(kickos_kseam_mpu POSTURE KICKOS_HAVE_MPU=1)
kickos_add_unit_test(NAME rr_slice SOURCES rr_slice.cc
  LIBRARIES kickos_kseam_mpu)
