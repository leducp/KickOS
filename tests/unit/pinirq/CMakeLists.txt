# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The pin interrupts of every chip that has them: the chip's own pin_irq.cc over the headers the
# board's build generates, on a model of its registers in place of them. cases/<chip>.h is the model.
include("${PROJECT_SOURCE_DIR}/tests/unit/common/chip_headers.cmake")
foreach(_row IN ITEMS
    "mk64f:frdmk64f:armv7m:arm/chip/mk64f" "virt_arm64:qemu-arm64:armv8a:arm64/chip/virt_arm64"
    "stm32f411:f411disco:armv7m:arm/chip/stm32f411" "sam3x8e:due:armv7m:arm/chip/sam3x8e"
    "rp2040:picopi:armv6m:arm/chip/rp2xxx" "rp2350:pizero2350:armv7m:arm/chip/rp2xxx"
    "imxrt1062:teensy41:armv7m:arm/chip/imxrt1062" "imx8mp:imx8mp-evk:armv8a:arm64/chip/imx8mp"
    "esp32:esp32-wroom:lx6:xtensa/chip/esp32" "esp32c6:esp32c6-wroom:rv32imac:riscv/chip/esp32c6"
    "rx72m:rx72m:rxv3:rx/chip/rx72m" "xmc4800:xmc4800-relax:armv7m:arm/chip/xmc4800"
    "cv1800b:milkv-duo:rv64imac:riscv/chip/cv1800b")
  string(REPLACE ":" ";" _row "${_row}")
  list(GET _row 0 _chip)
  list(GET _row 1 _board)
  list(GET _row 2 _arch)
  list(GET _row 3 _dir)
  kickos_chip_headers(${_chip} ${_board} ${_arch} _include _generated)
  set(_name "pinirq_${_chip}")
  kickos_add_unit_test(NAME ${_name} TEST_PREFIX ${_chip}.
    SOURCES pinirq.cc "${PROJECT_SOURCE_DIR}/arch/${_dir}/pin_irq.cc" ${KICKOS_CHIP_HEADERS_${_board}}
    INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/model" "${_include}" "${_generated}"
             "${PROJECT_SOURCE_DIR}/arch/${_dir}" "${PROJECT_SOURCE_DIR}/arch/include"
             "${PROJECT_SOURCE_DIR}/arch/common" "${PROJECT_SOURCE_DIR}/arch/arm/chip/${_chip}"
             "${PROJECT_SOURCE_DIR}/arch/sim/include"
             "${PROJECT_SOURCE_DIR}/kernel/include"
             "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include")
  # Ahead of the host build's own headers of those names, whose guards they share.
  target_compile_options(${_name} PRIVATE "SHELL:-include \"${_include}/kickos/chip_limits.h\""
                         "SHELL:-include \"${_include}/kickos/chip_mmap.h\"")
  target_compile_definitions(${_name} PRIVATE "PIN_CASES=\"cases/${_chip}.h\"")
endforeach()
