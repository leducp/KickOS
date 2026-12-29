# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# ETH0 with no cable: what it moves, what it counts and times, and what its DMA reaches.
add_executable(xmceth main.cc)
target_include_directories(xmceth PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
kickos_link_class_backends(xmceth eth)
kickos_app_system(xmceth COMPOSITION system.yaml)
kickos_emit_image(xmceth)
kickos_app_judge(xmceth tests/integration/check_app_arms.sh ARGS xmceth 33)
