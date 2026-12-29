# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# One program on two SPI buses, one it drives itself and one the packaged PL022 service serves, with the
# emulator's flash on the first (spiboth) and on the second (spiboth_swap)
# (tests/integration/check_spiboth.sh).
foreach(_form IN ITEMS "" -swap)
  string(REPLACE "-" "_" _t "spiboth${_form}")
  add_executable(${_t} main.cc)
  target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
  if(_form STREQUAL "-swap")
    target_compile_definitions(${_t} PRIVATE SPIBOTH_SWAP=1)
  else()
    target_compile_definitions(${_t} PRIVATE SPIBOTH_SWAP=0)
  endif()
  kickos_link_class_backends(${_t} spi)
  kickos_app_system(${_t} COMPOSITION systems/${KICKOS_CHIP}${_form}.yaml)
  kickos_emit_image(${_t})
endforeach()
