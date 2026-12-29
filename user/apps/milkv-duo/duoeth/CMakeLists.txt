# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# ETH0, whose PHY has no connector on this board: what it moves through its own loopback, what it counts and times.
add_executable(duoeth main.cc)
target_include_directories(duoeth PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
kickos_link_class_backends(duoeth eth)
kickos_app_system(duoeth COMPOSITION system.yaml)
kickos_emit_image(duoeth)
kickos_app_judge(duoeth tests/integration/check_app_arms.sh ARGS duoeth 28)
