# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

add_executable(i2cscan main.cc)
kickos_link_class_backends(i2cscan i2c)
target_include_directories(i2cscan PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
kickos_app_system(i2cscan COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(i2cscan)
kickos_app_judge(i2cscan tests/integration/check_i2cscan.sh)
