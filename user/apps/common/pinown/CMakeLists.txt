# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Three tasks on the pins of the PL061: one restarted, one lent another's.
add_executable(pinown main.cc)
target_include_directories(pinown PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
add_executable(pinown_holder holder.cc)
target_link_libraries(pinown_holder PRIVATE kickos)
kickos_app_system(pinown COMPOSITION system.yaml)
kickos_emit_image(pinown)
