# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# usbcon: the USB console, a program a composition runs as `program: usbcon` with
# `args: [<the USB device controller>, <the path it serves>]`. Objects here, which kickos_compose links into
# the executable `usbcon` of the project that names it (cmake/compose.cmake, kickos_shipped_program). The
# controller's code is one of them or part of the program's own: the class layer is a template over it.
get_property(_sources GLOBAL PROPERTY KICKOS_USBCON_ENGINE)
list(POP_FRONT _sources _engine)
list(APPEND _sources usbcon.cc)
add_library(kickos_program_usbcon OBJECT ${_sources})
target_link_libraries(kickos_program_usbcon PRIVATE kickos)
target_include_directories(kickos_program_usbcon PRIVATE "${_engine}" "${PROJECT_SOURCE_DIR}/system/include"
  "${PROJECT_SOURCE_DIR}/arch/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}")
target_compile_options(kickos_program_usbcon PRIVATE ${KICKOS_WARN_FLAGS})
# A source's options come after those the target takes from `kickos`, which turn both on.
set_source_files_properties(${_sources} PROPERTIES COMPILE_OPTIONS "-fno-exceptions;-fno-rtti")
target_compile_features(kickos_program_usbcon PRIVATE cxx_std_20)
# An executable's TU carries its stamp (<kickos/app.h>), and no other of this one's does.
set_source_files_properties(usbcon.cc PROPERTIES COMPILE_DEFINITIONS "KICKOS_APP_IMAGE=\"usbcon\"")
set_target_properties(kickos_program_usbcon PROPERTIES EXPORT_NAME program_usbcon)
kickos_export_targets(kickos_program_usbcon)
