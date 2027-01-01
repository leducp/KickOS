# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# system/service/i2c, the I2C bus service, against a scripted kernel and a bus with a few devices under the class's
# own calls: its main comes in under a name of its own, apart from the gate's, and its exit is the gate's.
# HOST-ONLY: program.cc defines public kos_* names.
set(_i2c "${PROJECT_SOURCE_DIR}/system/service/i2c/i2c.cc")
set_source_files_properties("${_i2c}" DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  PROPERTIES COMPILE_DEFINITIONS "main=i2c_main")
kickos_add_unit_test(NAME i2cprogram
  SOURCES program.cc "${_i2c}" "${PROJECT_SOURCE_DIR}/user/src/i2c_calls.cc"
          "${PROJECT_SOURCE_DIR}/user/src/server.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_link_options(i2cprogram PRIVATE "LINKER:--wrap=exit")
