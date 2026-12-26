# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

add_executable(mpu_fault main.cc)
kickos_app_default_ram(mpu_fault 8192)
kickos_emit_image(mpu_fault)
