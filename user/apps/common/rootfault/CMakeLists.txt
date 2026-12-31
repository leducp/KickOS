# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

add_executable(rootfault main.cc)
target_include_directories(rootfault PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
add_executable(rootfault_peer peer.cc)
target_link_libraries(rootfault_peer PRIVATE kickos)
kickos_app_default_ram(rootfault 4096 TASKS tasks.yaml)
kickos_emit_image(rootfault)
