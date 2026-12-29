# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# What several clients of one served SPI bus may rely on, and what a transaction survives
# (tests/integration/gates/spishare.cmake). The service is the shipped spi program's very source over an
# engine in software, which no board needs a controller for.
add_executable(spihold main.cc)
add_executable(spihold_bus bus.cc "${PROJECT_SOURCE_DIR}/system/service/spi/spi.cc")
target_include_directories(spihold_bus PRIVATE "${PROJECT_SOURCE_DIR}/system/include")
add_executable(spihold_rival rival.cc)
add_executable(spihold_victim victim.cc)
foreach(_t bus rival victim)
  target_link_libraries(spihold_${_t} PRIVATE kickos)
endforeach()
kickos_app_system(spihold COMPOSITION system.yaml)
kickos_emit_image(spihold)
