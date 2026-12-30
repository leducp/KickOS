# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Two I2C controllers of the chip on one bus: the board's /dev/i2c0, behind the `i2c` program and driven by
# the program itself, and target.cc, a device on it, on a controller of the chip whose slave registers it
# programs. The bus is two jumper wires, which systems/<board>.yaml names.
add_executable(i2cloop_target target.cc)
target_link_libraries(i2cloop_target PRIVATE kickos)

add_executable(i2cloop main.cc)
target_compile_definitions(i2cloop PRIVATE I2CLOOP_LOCAL=0)
kickos_app_system(i2cloop COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_app_judge(i2cloop tests/integration/check_i2cloop.sh ARGS service)

add_executable(i2cloop_own main.cc)
kickos_link_class_backends(i2cloop_own i2c)
target_compile_definitions(i2cloop_own PRIVATE I2CLOOP_LOCAL=1)
kickos_app_system(i2cloop_own COMPOSITION systems/${KICKOS_BOARD}-own.yaml)
kickos_app_judge(i2cloop_own tests/integration/check_i2cloop.sh ARGS own)

foreach(_t i2cloop i2cloop_own)
  target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
  kickos_emit_image(${_t})
endforeach()
