# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The GPIO class of every chip that has one: the real front (system/driver/front/gpio_front.cc) over
# the headers the board's build generates and the chip's own <kickos/driver/gpio_port.h>, on a host
# buffer in place of the port's window. cases/<chip>.h says what each call does to that buffer.
# HOST-ONLY: gpio.cc defines public kos_* names.
include("${PROJECT_SOURCE_DIR}/tests/unit/common/chip_headers.cmake")
foreach(_row IN ITEMS
    "mk64f:frdmk64f:armv7m:arm:mk64f" "xmc4800:xmc4800-relax:armv7m:arm:xmc" "stm32f411:f411disco:armv7m:arm:stm32f411"
    "sam3x8e:due:armv7m:arm:sam3x8e" "imxrt1062:teensy41:armv7m:arm:imxrt1062" "rp2040:picopi:armv6m:arm:rp2040"
    "rp2350:pizero2350:armv7m:arm:rp2350" "rx72m:rx72m:rxv3:rx:rx" "esp32c6:esp32c6-wroom:rv32imac:riscv:esp32c6"
    "esp32:esp32-wroom:lx6:xtensa:esp32" "imx8mp:imx8mp-evk:armv8a:arm64:imx8mp"
    "virt_arm64:qemu-arm64:armv8a:arm64:virt_arm64" "cv1800b:milkv-duo:rv64imac:riscv:cv1800b")
  string(REPLACE ":" ";" _row "${_row}")
  list(GET _row 0 _chip)
  list(GET _row 1 _board)
  list(GET _row 2 _arch)
  list(GET _row 3 _family)
  list(GET _row 4 _namespace)
  kickos_chip_headers(${_chip} ${_board} ${_arch} _include _generated)
  set(_name "gpio_${_chip}")
  # Ahead of the host build's own <kickos/chip_limits.h>, whose guard they share.
  set(_first -include "${_include}/kickos/chip_limits.h")
  kickos_add_unit_test(NAME ${_name} TEST_PREFIX ${_chip}.
    SOURCES gpio.cc "${PROJECT_SOURCE_DIR}/system/driver/front/gpio_front.cc"
            ${KICKOS_CHIP_HEADERS_${_board}}
    INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/model" "${_generated}" "${PROJECT_SOURCE_DIR}/arch/${_family}/chip/${_chip}/include"
             "${PROJECT_SOURCE_DIR}/tests/unit/drvbringup"
             "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
             "${PROJECT_BINARY_DIR}/generated/include")
  target_compile_options(${_name} PRIVATE ${_first})
  target_compile_definitions(${_name} PRIVATE "GPIO_CASES=\"cases/${_chip}.h\""
                             KICKOS_CHIP_NAMESPACE=kickos::${_namespace})
endforeach()
