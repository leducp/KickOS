# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A device's DMA memory outlives its driver, riding `dmawit`. QEMU's disk answers a read with zeroes 5 s
# after it is asked, PERIOD_NS in the app's report.h, and reads its descriptors at once.

if(NOT TARGET dmawit)
  return()
endif()
kickos_app_judge(dmawit tests/integration/check_app_arms.sh ARGS dmawit 12)
kickos_add_qemu_test(TARGET dmawit
  SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_app_arms.sh"
  ARGS dmawit 12
  QEMU_ARGS -global virtio-mmio.force-legacy=false
            -blockdev null-co,node-name=slow,size=1048576,read-zeroes=on,latency-ns=5000000000
            -device virtio-blk-device,drive=slow)
