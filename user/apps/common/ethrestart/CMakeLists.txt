# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# ethecho as a task the init restarts, crashed by its far end with frames under way.
add_executable(ethrestart main.cc)
target_compile_definitions(ethrestart PRIVATE ETHRESTART_LIVES=11) # `restart` in systems/, and the first
add_executable(ethrestart_echo ../ethecho/main.cc)
target_link_libraries(ethrestart_echo PRIVATE kickos)
kickos_link_class_backends(ethrestart_echo eth)
kickos_app_system(ethrestart COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(ethrestart)
