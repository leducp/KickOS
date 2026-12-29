# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

add_executable(sched_exit main.cc)
target_link_libraries(sched_exit PRIVATE KickOS::kickos KickOS::system_default)
kickos_emit_image(sched_exit)

# The same payload with the uart program for its console.
add_executable(sched_exit_served main.cc)
kickos_app_system(sched_exit_served COMPOSITION system.yaml)
kickos_emit_image(sched_exit_served)
