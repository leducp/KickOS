# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

if(NOT TARGET appsink)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../sinkdrv" "${CMAKE_CURRENT_BINARY_DIR}/sinkdrv")
endif()
add_executable(initdemo main.cc)
kickos_app_system(initdemo COMPOSITION system.yaml)
kickos_emit_image(initdemo)
