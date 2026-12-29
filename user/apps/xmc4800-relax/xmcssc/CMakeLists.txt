# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# USIC0-CH1 in SSC mode through the SPI class, two images of one source: xmcssc behind the packaged
# service, and xmcssc_own holding the channel's window and its line. Each is judged from a silicon
# capture.
add_executable(xmcssc main.cc)
target_compile_definitions(xmcssc PRIVATE XMCSSC_LOCAL=0)
kickos_app_system(xmcssc COMPOSITION systems/proxy.yaml)
kickos_emit_image(xmcssc)
kickos_app_judge(xmcssc tests/integration/check_xmcssc.sh ARGS service)

# Two clients of the packaged service, the second refused the chip select of the first: the
# owner is the image xmcssc_selects, the intruder the program xmcssc_selects_intruder.
add_executable(xmcssc_selects selects.cc)
add_executable(xmcssc_selects_intruder selects_intruder.cc)
target_link_libraries(xmcssc_selects_intruder PRIVATE kickos)
kickos_app_system(xmcssc_selects COMPOSITION systems/selects.yaml)
kickos_emit_image(xmcssc_selects)
kickos_app_judge(xmcssc_selects tests/integration/check_spi_selects.sh ARGS xmcselects)

add_executable(xmcssc_own main.cc)
kickos_link_class_backends(xmcssc_own spi)
target_compile_definitions(xmcssc_own PRIVATE XMCSSC_LOCAL=1)
kickos_app_system(xmcssc_own COMPOSITION systems/local.yaml)
kickos_emit_image(xmcssc_own)
kickos_app_judge(xmcssc_own tests/integration/check_xmcssc.sh ARGS own)

foreach(_t xmcssc xmcssc_own xmcssc_selects xmcssc_selects_intruder)
  target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
endforeach()
