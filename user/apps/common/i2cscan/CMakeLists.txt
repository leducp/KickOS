# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

add_executable(i2cscan main.cc)
kickos_link_class_backends(i2cscan i2c)
kickos_app_system(i2cscan COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(i2cscan)
kickos_app_judge(i2cscan tests/integration/check_i2cscan.sh)
