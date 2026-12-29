# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# spi: the SPI bus service, a program a composition runs as `program: spi` with
# `args: [<the bus>, <the path it serves>]`. An object here, which kickos_compose links into the
# executable `spi` of the project that names it (cmake/compose.cmake, kickos_shipped_program).
add_library(kickos_program_spi OBJECT spi.cc)
target_link_libraries(kickos_program_spi PRIVATE kickos)
target_compile_options(kickos_program_spi PRIVATE ${KICKOS_WARN_FLAGS})
# A source's options come after those the target takes from `kickos`, which turn both on.
set_source_files_properties(spi.cc PROPERTIES COMPILE_OPTIONS "-fno-exceptions;-fno-rtti")
target_compile_features(kickos_program_spi PRIVATE cxx_std_20)
# An executable's TU carries its stamp (<kickos/app.h>), and no other of this one's does.
target_compile_definitions(kickos_program_spi PRIVATE KICKOS_APP_IMAGE="spi")
set_target_properties(kickos_program_spi PROPERTIES EXPORT_NAME program_spi)
kickos_export_targets(kickos_program_spi)
