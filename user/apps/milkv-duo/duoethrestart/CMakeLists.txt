# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A driver of ETH0 the init restarts, which crashes with a full transmit ring.
add_executable(duoethrestart main.cc)
target_include_directories(duoethrestart PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
add_executable(duoethrestart_port port.cc)
target_include_directories(duoethrestart_port PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
target_link_libraries(duoethrestart_port PRIVATE kickos)
kickos_link_class_backends(duoethrestart_port eth)
kickos_app_system(duoethrestart COMPOSITION system.yaml)
kickos_emit_image(duoethrestart)
kickos_app_judge(duoethrestart tests/integration/check_app_arms.sh ARGS duoethrestart 5)
