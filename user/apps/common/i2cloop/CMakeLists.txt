# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Two I2C controllers of the chip on one bus: the board's /dev/i2c0, behind the `i2c` program and driven by
# the program itself, and target.cc, a device on it, on a controller of the chip whose slave registers it
# programs. The bus is two jumper wires, which systems/<board>.yaml names.
kickos_app_has_system(_own "${CMAKE_CURRENT_SOURCE_DIR}" -own)
set(_forms i2cloop)
if(_own)
  list(APPEND _forms i2cloop_own)
endif()
add_executable(i2cloop_target target.cc)
target_link_libraries(i2cloop_target PRIVATE kickos)
kickos_program_link(i2cloop_target)

add_executable(i2cloop main.cc)
target_compile_definitions(i2cloop PRIVATE I2CLOOP_LOCAL=0)
kickos_app_board_system(i2cloop)
kickos_app_judge(i2cloop tests/integration/check_i2cloop.sh ARGS service)

if(_own)
  add_executable(i2cloop_own main.cc)
  kickos_link_class_backends(i2cloop_own i2c)
  target_compile_definitions(i2cloop_own PRIVATE I2CLOOP_LOCAL=1)
  kickos_app_board_system(i2cloop_own -own)
  kickos_app_judge(i2cloop_own tests/integration/check_i2cloop.sh ARGS own)
endif()

foreach(_t IN LISTS _forms)
  target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
  kickos_emit_image(${_t})
endforeach()
