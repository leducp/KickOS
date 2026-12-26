# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# main's THREADS budget where a board variant does not run the bench on 6, as
# <board>/<variant>=<threads>: 3 where the arena seats fewer, 9 where a kernel above two cores runs
# the workloads whole, eight threads beside main. The walks seat what it leaves.
set(_userbench_cases
  microbit/base=3
  due/base=3
  esp32c6-wroom/amp2=3
  qemu-arm64/smp=9
  qemu-arm64/smp12=9
  qemu-arm64/smpiso=9
  qemu-arm64/gicv3=9
  qemu-arm64/a710=9
  qemu-riscv64/smp=9
  qemu-x86_64/smp4=9
  qemu-x86_64/smp8=9
  qemu-x86_64/smp12=9)
set(_userbench_threads 6)
foreach(_row IN LISTS _userbench_cases)
  string(REPLACE "=" ";" _row "${_row}")
  list(GET _row 0 _variant)
  if(_variant STREQUAL "${KICKOS_BOARD}/${KICKOS_CONFIG_VARIANT}")
    list(GET _row 1 _userbench_threads)
  endif()
endforeach()
# Above one core, w2's pinned pairs, at most four, beside main.
if(KICKOS_KERNEL_CORES GREATER 1)
  set(_userbench_pairs ${KICKOS_KERNEL_CORES})
  if(_userbench_pairs GREATER 4)
    set(_userbench_pairs 4)
  endif()
  math(EXPR _userbench_need "2 * ${_userbench_pairs} + 1")
  if(_userbench_threads LESS _userbench_need)
    message(FATAL_ERROR "userbench: main has ${_userbench_threads} threads, and w2 on "
      "${KICKOS_KERNEL_CORES} cores needs ${_userbench_need}: name this variant in the table above")
  endif()
endif()
# The block main lends its cross-task pair (XT_WORDS_BYTES). Where the arena holds none past its
# default stacks, the heap, which the bench does not use, makes room for it.
set(_userbench_ram 256)
if(KICKOS_ARCH STREQUAL "sim")
  set(_userbench_ram 4096) # a region is a host page
endif()
kickos_app_ram(USERBENCH_RAM ${_userbench_ram} ", ")
set(USERBENCH_HEAP "")
if(KICKOS_BOARD MATCHES "^(microbit|due|f411disco|blackpill)$"
   OR (KICKOS_CHIP STREQUAL "esp32c6" AND KICKOS_AMP_OWN_IMAGE))
  set(USERBENCH_HEAP "\nheap: 0")
endif()
configure_file(system.yaml.in "${CMAKE_CURRENT_BINARY_DIR}/system.yaml" @ONLY)

add_executable(userbench main.cc walk.cc)
target_include_directories(userbench PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
target_compile_definitions(userbench PRIVATE USERBENCH_THREADS=${_userbench_threads})
# Task text runs from flash on the ESP32, and on the C6 on every image but an own-image LP
# node's (arch/riscv/chip/esp32c6/esp32c6_flash.ld.h); gates/userbench.cmake tells the judge.
set(_userbench_flash_text OFF)
if(KICKOS_CHIP STREQUAL "esp32")
  set(_userbench_flash_text ON)
elseif(KICKOS_CHIP STREQUAL "esp32c6")
  if(NOT KICKOS_AMP_OWN_IMAGE OR KICKOS_AMP_NODE_ID EQUAL 0)
    set(_userbench_flash_text ON)
  endif()
endif()
if(_userbench_flash_text)
  target_compile_definitions(userbench PRIVATE USERBENCH_FLASH_TEXT=1)
endif()
set_target_properties(userbench PROPERTIES USERBENCH_FLASH_TEXT ${_userbench_flash_text})
add_executable(userbench_peer peer.cc)
target_link_libraries(userbench_peer PRIVATE kickos)
kickos_app_system(userbench COMPOSITION "${CMAKE_CURRENT_BINARY_DIR}/system.yaml")
kickos_emit_image(userbench)
