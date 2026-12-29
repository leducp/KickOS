# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The board's /dev/spi0 through the SPI class, its DW_apb_ssi turned back on itself inside the chip: no wire and
# no device. The parent builds it on the boards systems/ has a composition for.
add_executable(ssiloop main.cc)
target_include_directories(ssiloop PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
kickos_link_class_backends(ssiloop spi gpio)
kickos_app_system(ssiloop COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(ssiloop)
kickos_app_judge(ssiloop tests/integration/check_ssiloop.sh)
