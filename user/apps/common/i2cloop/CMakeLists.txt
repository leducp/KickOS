# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Two I2C controllers of the chip on one bus: main drives the board's /dev/i2c0 through the class, and
# target.cc is a device on it, on a controller of the chip whose slave registers it programs. The bus is
# two jumper wires, which systems/<board>.yaml names.
add_executable(i2cloop main.cc)
kickos_link_class_backends(i2cloop i2c)
add_executable(i2cloop_target target.cc)
target_link_libraries(i2cloop_target PRIVATE kickos)
kickos_app_system(i2cloop COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(i2cloop)
kickos_app_judge(i2cloop tests/integration/check_i2cloop.sh)
