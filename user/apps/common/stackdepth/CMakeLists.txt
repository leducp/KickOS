# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Two images off one source. Mode 0 panics and nothing else; mode 1 drives the grant-carrying
# spawn first, of stackdepth_peer. The block records a maximum, so the difference between the two
# readings is what the spawn arm reached.
add_executable(stackdepth_peer peer.cc)
target_link_libraries(stackdepth_peer PRIVATE kickos)
foreach(_mode 0 1)
  add_executable(stackdepth${_mode} main.cc)
  kickos_app_default_ram(stackdepth${_mode} 1024 TASKS tasks.yaml)
  kickos_emit_image(stackdepth${_mode})
  target_compile_definitions(stackdepth${_mode} PRIVATE KICKOS_SD_MODE=${_mode})
endforeach()
