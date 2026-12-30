# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The ENET with no cable, in one flash: what it moves and counts, then a driver that dies with a full transmit ring.
add_executable(teensyeth main.cc)
target_include_directories(teensyeth PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
add_executable(teensyeth_port port.cc)
target_include_directories(teensyeth_port PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
target_link_libraries(teensyeth_port PRIVATE kickos)
kickos_link_class_backends(teensyeth_port eth)
kickos_app_system(teensyeth COMPOSITION system.yaml)
kickos_emit_image(teensyeth)
kickos_app_judge(teensyeth tests/integration/check_app_arms.sh ARGS teensyeth 27
                 WINDOW 60)
