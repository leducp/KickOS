# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# DSPI0 through the SPI class, two images of one source: k64dspi behind the packaged service, and
# k64dspi_own driving the controller itself. Each is judged from a silicon capture.
add_executable(k64dspi main.cc)
target_compile_definitions(k64dspi PRIVATE K64DSPI_LOCAL=0)
kickos_app_system(k64dspi COMPOSITION systems/proxy.yaml)
kickos_app_judge(k64dspi tests/integration/check_k64dspi.sh ARGS service)

add_executable(k64dspi_own main.cc)
kickos_link_class_backends(k64dspi_own spi)
target_compile_definitions(k64dspi_own PRIVATE K64DSPI_LOCAL=1)
kickos_app_system(k64dspi_own COMPOSITION systems/local.yaml)
kickos_app_judge(k64dspi_own tests/integration/check_k64dspi.sh ARGS own)

foreach(_t k64dspi k64dspi_own)
  target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
  kickos_emit_image(${_t})
endforeach()

# Two clients of the packaged service, the second refused the chip select of the first: the
# owner is the image k64dspi_selects, the intruder the program k64dspi_selects_intruder.
add_executable(k64dspi_selects selects.cc)
add_executable(k64dspi_selects_intruder selects_intruder.cc)
foreach(_t k64dspi_selects k64dspi_selects_intruder)
  target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
endforeach()
target_link_libraries(k64dspi_selects_intruder PRIVATE kickos)
kickos_app_system(k64dspi_selects COMPOSITION systems/selects.yaml)
kickos_emit_image(k64dspi_selects)
kickos_app_judge(k64dspi_selects tests/integration/check_spi_selects.sh ARGS k64selects)

# What is on the wire, which the operator states. Default: the LAN9252 BYTE_TEST probe (EasyCAT
# shield, GPIO CS on D9/PTC4). ON: the SOUT->SIN loopback self-test (shield off, PTD2 to PTD3
# jumper in place). The judge reads this from the build's cache.
option(K64DSPI_LOOPBACK
  "Build k64dspi and k64dspi_own as the SOUT->SIN loopback self-test instead of the LAN9252 probe" OFF)
if(K64DSPI_LOOPBACK)
  target_compile_definitions(k64dspi PRIVATE K64DSPI_LOOPBACK=1)
  target_compile_definitions(k64dspi_own PRIVATE K64DSPI_LOOPBACK=1)
endif()

# The slot witness of a task that drives DSPI0 itself, both endings in every configure:
# k64dspi_death ends the holder with the bus open, k64dspi_close closes it first and probes from the
# holder's own task. Neither needs a fitting. The watcher is the image k64dspi_<arm>, the holder the
# program k64dspi_<arm>_holder.
# The probe both arms create once the holder has ended.
add_executable(k64dspi_probe probe.cc)
target_link_libraries(k64dspi_probe PRIVATE kickos)

foreach(_arm death close)
  add_executable(k64dspi_${_arm} watch.cc)
  target_include_directories(k64dspi_${_arm} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
  add_executable(k64dspi_${_arm}_holder holder.cc)
  if(_arm STREQUAL "close")
    target_compile_definitions(k64dspi_${_arm}_holder PRIVATE K64DSPI_CLOSE_ARM=1)
  else()
    target_compile_definitions(k64dspi_${_arm}_holder PRIVATE K64DSPI_CLOSE_ARM=0)
  endif()
  kickos_link_class_backends(k64dspi_${_arm}_holder spi)
  target_link_libraries(k64dspi_${_arm}_holder PRIVATE kickos)
  kickos_app_system(k64dspi_${_arm} COMPOSITION systems/witness_${_arm}.yaml)
  kickos_emit_image(k64dspi_${_arm})
  kickos_app_judge(k64dspi_${_arm} tests/integration/check_k64dspi_witness.sh ARGS ${_arm})
endforeach()
