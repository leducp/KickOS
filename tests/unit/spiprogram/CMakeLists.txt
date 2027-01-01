# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# system/service/spi, the SPI bus service, against a scripted kernel and a recording engine under the class's
# own calls: its main comes in under a name of its own, apart from the gate's, and its exit is the gate's.
# HOST-ONLY: program.cc defines public kos_* names.
set(_spi "${PROJECT_SOURCE_DIR}/system/service/spi/spi.cc")
set_source_files_properties("${_spi}" DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  PROPERTIES COMPILE_DEFINITIONS "main=spi_main")
kickos_add_unit_test(NAME spiprogram
  SOURCES program.cc "${_spi}" "${PROJECT_SOURCE_DIR}/user/src/spi_calls.cc"
          "${PROJECT_SOURCE_DIR}/user/src/server.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_link_options(spiprogram PRIVATE "LINKER:--wrap=exit")
