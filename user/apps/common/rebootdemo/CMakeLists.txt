# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

add_executable(rebootdemo main.cc)
kickos_app_system(rebootdemo COMPOSITION system.yaml)
kickos_emit_image(rebootdemo)

# The same program under a composition stating no PSCI, where the reset has nothing to call. One
# core only: a kernel driving several needs PSCI to start them.
if(KICKOS_CHIP STREQUAL "virt_arm64" AND KICKOS_NUM_CORES EQUAL 1 AND NOT KICKOS_AMP_NODE)
  add_executable(rebootdemo_no_psci main.cc)
  kickos_app_system(rebootdemo_no_psci COMPOSITION system-no-psci.yaml)
  kickos_emit_image(rebootdemo_no_psci)
endif()
