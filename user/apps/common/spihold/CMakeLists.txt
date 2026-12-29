# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# What several clients of one served SPI bus may rely on, and what a transaction survives
# (tests/integration/gates/spishare.cmake). The service is <kickos/sys/spi_service.h>'s over an engine in
# software, which no board needs a controller for.
kickos_add_driver(spihold_bus LOCAL SOURCES bus.cc BLOCK none BARRIER none POSTURE retain
                  START spihold_bus_start BUS RIGHTS transfer
                  THREAD service ENTRY bus_thread CAPS ep:wait hold:wait
                  THREAD doom ENTRY doom_thread)
add_executable(spihold main.cc)
foreach(_t rival victim)
  add_executable(spihold_${_t} ${_t}.cc)
  target_link_libraries(spihold_${_t} PRIVATE kickos)
endforeach()
kickos_app_system(spihold COMPOSITION system.yaml LOCAL_DRIVERS)
kickos_emit_image(spihold)
