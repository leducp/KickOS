# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The board's /dev/spi0 with its MOSI pin wired to its MISO pin, behind the packaged PL022 service and
# driven by the program itself. The parent builds it on the boards systems/ has a composition for.
add_executable(spiloop main.cc)
kickos_link_class_backends(spiloop spi)
target_compile_definitions(spiloop PRIVATE SPILOOP_LOCAL=0)
kickos_app_system(spiloop COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_app_judge(spiloop tests/integration/check_spiloop.sh ARGS service)

add_executable(spiloop_own main.cc)
kickos_link_class_backends(spiloop_own spi)
target_compile_definitions(spiloop_own PRIVATE SPILOOP_LOCAL=1)
kickos_app_system(spiloop_own COMPOSITION systems/${KICKOS_BOARD}-own.yaml)
kickos_app_judge(spiloop_own tests/integration/check_spiloop.sh ARGS own)

foreach(_t spiloop spiloop_own)
  target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
  kickos_emit_image(${_t})
endforeach()
