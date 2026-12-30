# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Two clients of one served I2C bus, each with an address of its own, through a device that holds the bus and
# the deaths of the service (tests/integration/gates/i2cshare.cmake). The service is the shipped i2c program's
# very source over a bus in software, which no board needs a controller or a wire for.
add_executable(i2cshare main.cc)
add_executable(i2cshare_bus bus.cc "${PROJECT_SOURCE_DIR}/system/service/i2c/i2c.cc")
target_include_directories(i2cshare_bus PRIVATE "${PROJECT_SOURCE_DIR}/system/include")
add_executable(i2cshare_peer peer.cc)
foreach(_t bus peer)
  target_link_libraries(i2cshare_${_t} PRIVATE kickos)
endforeach()
kickos_app_system(i2cshare COMPOSITION system.yaml)
kickos_emit_image(i2cshare)
kickos_app_judge(i2cshare tests/integration/check_app_arms.sh ARGS i2cshare 25)
