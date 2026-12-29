# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Several tasks sharing one served SPI bus, and what a transaction on it survives.

if(TARGET spishare)
  kickos_add_qemu_test(TARGET spishare SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_spishare.sh")
endif()
if(TARGET spihold)
  kickos_add_qemu_test(TARGET spihold SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_app_arms.sh"
    ARGS spihold 100 "failed to start")
endif()
