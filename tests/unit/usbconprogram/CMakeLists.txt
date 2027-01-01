# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# system/service/usbcon, the USB console, against a scripted kernel and a model of its controller and host,
# which fake/ names in a chip's place: its main comes in under a name of its own, apart from the gate's, and
# its exit is the gate's. HOST-ONLY: program.cc defines public kos_* names. crlf is a board whose console
# expands a newline.
set(_usbcon "${PROJECT_SOURCE_DIR}/system/service/usbcon/usbcon.cc")
set_source_files_properties("${_usbcon}" DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  PROPERTIES COMPILE_DEFINITIONS "main=usbcon_main")
foreach(_crlf "raw;0" "crlf;1")
  list(GET _crlf 0 _crlf_name)
  list(GET _crlf 1 _crlf_value)
  kickos_add_unit_test(NAME usbconprogram_${_crlf_name} TEST_PREFIX "${_crlf_name}."
    SOURCES program.cc "${_usbcon}" "${PROJECT_SOURCE_DIR}/user/src/console_ring.cc"
            "${PROJECT_SOURCE_DIR}/user/src/server.cc"
    INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/fake"
             "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
             "${PROJECT_SOURCE_DIR}/kernel/include" "${PROJECT_BINARY_DIR}/generated/include"
    POSTURE KICKOS_CONSOLE_CRLF=${_crlf_value})
  target_link_options(usbconprogram_${_crlf_name} PRIVATE "LINKER:--wrap=exit")
endforeach()
