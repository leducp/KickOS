# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The ENET with no cable: what it moves, what it counts, and that its DMA leaves its own block alone.
add_executable(k64eth main.cc)
target_include_directories(k64eth PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
kickos_link_class_backends(k64eth eth)
kickos_app_system(k64eth COMPOSITION system.yaml)
kickos_emit_image(k64eth)
kickos_app_judge(k64eth tests/integration/check_app_arms.sh ARGS k64eth 22)
