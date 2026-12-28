# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# USIC0-CH1 in SSC mode through the SPI class, two images of one source: xmcssc behind the packaged
# service, and xmcssc_own holding the channel's window and its line. Each is judged from a silicon
# capture.
add_executable(xmcssc main.cc)
kickos_link_class_backends(xmcssc spi)
target_compile_definitions(xmcssc PRIVATE XMCSSC_LOCAL=0)
kickos_app_system(xmcssc COMPOSITION systems/proxy.yaml)
kickos_emit_image(xmcssc)
kickos_app_judge(xmcssc tests/integration/check_xmcssc.sh ARGS service)

# Two clients of the packaged service on a device slot each, the second refused the first's: the
# holder is the image xmcssc_slots, the intruder the program xmcssc_slots_intruder.
add_executable(xmcssc_slots slots.cc)
kickos_link_class_backends(xmcssc_slots spi)
add_executable(xmcssc_slots_intruder slots_intruder.cc)
kickos_link_class_backends(xmcssc_slots_intruder spi)
target_link_libraries(xmcssc_slots_intruder PRIVATE kickos)
kickos_app_system(xmcssc_slots COMPOSITION systems/slots.yaml)
kickos_emit_image(xmcssc_slots)
kickos_app_judge(xmcssc_slots tests/integration/check_spi_slots.sh ARGS xmcslots)

add_executable(xmcssc_own main.cc)
kickos_link_class_backends(xmcssc_own spi)
target_compile_definitions(xmcssc_own PRIVATE XMCSSC_LOCAL=1)
kickos_app_system(xmcssc_own COMPOSITION systems/local.yaml)
kickos_emit_image(xmcssc_own)
kickos_app_judge(xmcssc_own tests/integration/check_xmcssc.sh ARGS own)

foreach(_t xmcssc xmcssc_own xmcssc_slots xmcssc_slots_intruder)
  target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
endforeach()
