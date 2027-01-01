# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Two pairs of tasks that use each other, the client above its server in one and below it in the other.
add_executable(anyorder_peer peer.cc)
target_link_libraries(anyorder_peer PRIVATE kickos)
add_executable(anyorder main.cc)
kickos_app_system(anyorder COMPOSITION system.yaml)
kickos_emit_image(anyorder)
