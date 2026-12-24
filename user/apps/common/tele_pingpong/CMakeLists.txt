# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

add_executable(tele_pingpong main.cc)
kickos_app_system(tele_pingpong COMPOSITION system.yaml)
kickos_emit_image(tele_pingpong)
