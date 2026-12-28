# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A serial flash on /dev/spi0: behind the packaged PL022 service, and driven by the program itself over
# the same engine (tests/integration/check_spiflash.sh).
add_executable(spiflash main.cc)
target_compile_definitions(spiflash PRIVATE SPIFLASH_LOCAL=0)
kickos_app_system(spiflash COMPOSITION systems/${KICKOS_CHIP}.yaml)

add_executable(spiflash_own main.cc)
target_compile_definitions(spiflash_own PRIVATE SPIFLASH_LOCAL=1)
target_link_libraries(spiflash_own PRIVATE KickOS::kickos_spi_pl022spi)
kickos_app_system(spiflash_own COMPOSITION systems/${KICKOS_CHIP}-own.yaml)

foreach(_t spiflash spiflash_own)
  target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
  kickos_emit_image(${_t})
endforeach()
