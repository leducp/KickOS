# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# uart: the UART driver, a program a composition runs as `program: uart` with
# `args: [<the UART>, <the path it serves>]`. An object here, which kickos_compose links into the
# executable `uart` of the project that names it (cmake/compose.cmake, kickos_shipped_program).
add_library(kickos_program_uart OBJECT uart.cc)
target_link_libraries(kickos_program_uart PRIVATE kickos)
target_compile_options(kickos_program_uart PRIVATE ${KICKOS_WARN_FLAGS})
# A source's options come after those the target takes from `kickos`, which turn both on.
set_source_files_properties(uart.cc PROPERTIES COMPILE_OPTIONS "-fno-exceptions;-fno-rtti")
target_compile_features(kickos_program_uart PRIVATE cxx_std_20)
# An executable's TU carries its stamp (<kickos/app.h>), and no other of this one's does.
target_compile_definitions(kickos_program_uart PRIVATE KICKOS_APP_IMAGE="uart")
set_target_properties(kickos_program_uart PROPERTIES EXPORT_NAME program_uart)
kickos_export_targets(kickos_program_uart)
