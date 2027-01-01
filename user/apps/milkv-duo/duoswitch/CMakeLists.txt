# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The two nodes of the pair over the clocks and the resets they share.
add_executable(duoswitch main.cc)
target_include_directories(duoswitch PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
add_executable(duoswitch_driver driver.cc)
target_include_directories(duoswitch_driver PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
target_link_libraries(duoswitch_driver PRIVATE kickos)
kickos_program_link(duoswitch_driver)
kickos_app_partition(duoswitch node0.yaml node1.yaml)
kickos_emit_image(duoswitch)
kickos_app_judge(duoswitch tests/integration/check_app_arms.sh ARGS duoswitch 16)
