# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A program that serves a path and signals the task that watches it.
add_executable(svcwatch main.cc)
add_executable(svcwatch_server server.cc)
target_link_libraries(svcwatch_server PRIVATE kickos)
kickos_app_system(svcwatch COMPOSITION system.yaml)
kickos_emit_image(svcwatch)
