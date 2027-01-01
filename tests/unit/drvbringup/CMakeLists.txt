# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The driver classes and their engines on the host.

# The client calls of <kickos/sys/uart.h>, over a reply forged there. HOST-ONLY: uart_client.cc defines
# public kos_* names.
kickos_add_unit_test(NAME drv_uart_client
  SOURCES uart_client.cc "${PROJECT_SOURCE_DIR}/user/src/request.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")

# The rights a request of a bus service needs of its client's badge.
kickos_add_unit_test(NAME drv_bus_rights
  SOURCES bus_rights.cc
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")

# The SPI class's open and connect, over a board device table, a recording engine and a service of one
# answer. classfront/ holds the board_devices.h the open reads. HOST-ONLY: spi_front.cc defines public
# kos_* names.
kickos_add_unit_test(NAME drv_spi_front
  SOURCES spi_front.cc
          "${PROJECT_SOURCE_DIR}/system/driver/front/spi_front.cc"
          "${PROJECT_SOURCE_DIR}/user/src/spi_calls.cc"
          "${PROJECT_SOURCE_DIR}/user/src/spi_connect.cc" "${PROJECT_SOURCE_DIR}/user/src/request.cc"
  INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/classfront"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_compile_definitions(drv_spi_front PRIVATE KICKOS_CHIP_NAMESPACE=kickos::testchip)

# The SPI class on a served bus, with no engine in the program, answered by a forged service reply.
# HOST-ONLY: spi_client.cc defines public kos_* names.
kickos_add_unit_test(NAME drv_spi_proxy
  SOURCES spi_client.cc "${PROJECT_SOURCE_DIR}/user/src/spi_calls.cc"
          "${PROJECT_SOURCE_DIR}/user/src/spi_connect.cc" "${PROJECT_SOURCE_DIR}/user/src/request.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")

# The I2C class on a served bus, answered by a forged service reply.
# HOST-ONLY: i2c_client.cc defines public kos_* names.
kickos_add_unit_test(NAME drv_i2c_proxy
  SOURCES i2c_client.cc "${PROJECT_SOURCE_DIR}/user/src/i2c_calls.cc"
          "${PROJECT_SOURCE_DIR}/user/src/i2c_connect.cc" "${PROJECT_SOURCE_DIR}/user/src/request.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")

# The board_devices.h the UART and USIC engines below read.
set(BOARD_ROWS "${PROJECT_SOURCE_DIR}/tests/unit/common/board_rows")

# The USIC SSC engine's and UART backend's routing of their events onto their line's index, over
# a host buffer for a window, which seam/'s MMIO accessors reach. HOST-ONLY:
# usic_route.cc defines public kos_* names.
kickos_add_unit_test(NAME drv_usic_route
  SOURCES usic_route.cc
          "${PROJECT_SOURCE_DIR}/system/driver/front/spi_front.cc" "${PROJECT_SOURCE_DIR}/user/src/spi_calls.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/xmc4800/spi_usic.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/xmc4800/uart_usic.cc"
  INCLUDES "${BOARD_ROWS}" "${PROJECT_SOURCE_DIR}/arch/arm/chip/xmc4800" "${PROJECT_SOURCE_DIR}/arch/arm/chip/xmc4800/class"
           "${PROJECT_SOURCE_DIR}/tests/unit/common"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_usic_route BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam")
target_compile_options(drv_usic_route PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/usic_mmap.h")
target_compile_definitions(drv_usic_route PRIVATE KICKOS_CHIP_NAMESPACE=kickos::boardrows)

# The USIC SSC engine's bound on a word whose receive event never comes, and its open after a driver
# that died, over a model of its channel. usic_stall.cc answers kos_notify_wait, which is how a case
# times a word. seam/ is searched first: its MMIO accessors call the model. HOST-ONLY:
# usic_stall.cc defines public kos_* names.
kickos_add_unit_test(NAME drv_usic_stall
  SOURCES usic_stall.cc
          "${PROJECT_SOURCE_DIR}/system/driver/front/spi_front.cc" "${PROJECT_SOURCE_DIR}/user/src/spi_calls.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/xmc4800/spi_usic.cc"
  INCLUDES "${BOARD_ROWS}" "${PROJECT_SOURCE_DIR}/arch/arm/chip/xmc4800"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_usic_stall BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam")
target_compile_options(drv_usic_stall PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/usic_mmap.h")
target_compile_definitions(drv_usic_stall PRIVATE KICKOS_CHIP_NAMESPACE=kickos::boardrows)

# The same engine over a model of two channels that clocks words in time, for what a thread that ended leaves to the
# next one. seam/ is searched first: its MMIO accessors call the model. HOST-ONLY: spi_host.h, which spi_usic.cc
# includes, defines public kos_* names.
kickos_add_unit_test(NAME drv_spi_usic
  SOURCES spi_usic.cc
          "${PROJECT_SOURCE_DIR}/system/driver/front/spi_front.cc" "${PROJECT_SOURCE_DIR}/user/src/spi_calls.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/xmc4800/spi_usic.cc"
  INCLUDES "${BOARD_ROWS}" "${PROJECT_SOURCE_DIR}/arch/arm/chip/xmc4800" "${PROJECT_SOURCE_DIR}/tests/unit/common"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_spi_usic BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam")
target_compile_options(drv_spi_usic PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/usic_mmap.h")
target_compile_definitions(drv_spi_usic PRIVATE KICKOS_CHIP_NAMESPACE=kickos::boardrows)

# The RX72M RIICa engine behind the I2C class front, over a model of one channel driving the
# shared wire of tests/unit/common. seam/ is searched first: its MMIO accessors call the model.
# HOST-ONLY: riic_engine.cc defines public kos_* names.
kickos_add_unit_test(NAME drv_riic_engine
  SOURCES riic_engine.cc riic/riic_model.cc
          "${PROJECT_SOURCE_DIR}/system/driver/rx72m/i2c/riic.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/front/i2c_front.cc" "${PROJECT_SOURCE_DIR}/user/src/i2c_calls.cc"
  INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/riic" "${PROJECT_SOURCE_DIR}/arch/rx/chip/rx72m"
           "${PROJECT_SOURCE_DIR}/system/driver/rx72m/i2c" "${PROJECT_SOURCE_DIR}/tests/unit/common"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_riic_engine BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam")
target_compile_definitions(drv_riic_engine PRIVATE KICKOS_CHIP_NAMESPACE=kickos::rx)

# The K64F DSPI engine's bound on a frame that never completes, its open and its close, over host
# buffers for its window and ports, its chip selects through the real GPIO class. dspi_stall.cc
# answers dspi_rx_count, which is how a case times a received frame. HOST-ONLY: dspi_stall.cc defines
# public kos_* names.
include("${PROJECT_SOURCE_DIR}/tests/unit/common/chip_headers.cmake")
kickos_chip_headers(mk64f frdmk64f armv7m _k64_include _k64_generated)
kickos_add_unit_test(NAME drv_dspi_stall
  SOURCES dspi_stall.cc ${KICKOS_CHIP_HEADERS_frdmk64f}
          "${PROJECT_SOURCE_DIR}/system/driver/front/gpio_front.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/mk64f/spi_dspi.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/front/spi_front.cc" "${PROJECT_SOURCE_DIR}/user/src/spi_calls.cc"
  INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/dspi" "${_k64_generated}"
           "${PROJECT_SOURCE_DIR}/arch/arm/chip/mk64f/class" "${PROJECT_SOURCE_DIR}/arch/arm/chip/mk64f/include"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_compile_options(drv_dspi_stall PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/dspi_mmap.h"
                       "SHELL:-include ${_k64_include}/kickos/chip_limits.h")
target_compile_definitions(drv_dspi_stall PRIVATE KICKOS_CHIP_NAMESPACE=kickos::mk64f)

# The same engine over a model of two modules, with the FRDM-K64F's board rows and its chip select through the
# real GPIO class. gpio/model/ and seam/ are searched first: their accessors call the model. HOST-ONLY:
# spi_host.h, which spi_dspi.cc includes, defines public kos_* names.
kickos_add_unit_test(NAME drv_spi_dspi
  SOURCES spi_dspi.cc ${KICKOS_CHIP_HEADERS_frdmk64f}
          "${PROJECT_SOURCE_DIR}/system/driver/front/gpio_front.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/mk64f/spi_dspi.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/front/spi_front.cc" "${PROJECT_SOURCE_DIR}/user/src/spi_calls.cc"
  INCLUDES "${_k64_generated}" "${PROJECT_SOURCE_DIR}/tests/unit/common"
           "${PROJECT_SOURCE_DIR}/arch/arm/chip/mk64f/class" "${PROJECT_SOURCE_DIR}/arch/arm/chip/mk64f/include"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_spi_dspi BEFORE PRIVATE "${PROJECT_SOURCE_DIR}/tests/unit/gpio/model"
                           "${CMAKE_CURRENT_SOURCE_DIR}/seam" "${_k64_include}")
target_compile_definitions(drv_spi_dspi PRIVATE KICKOS_CHIP_NAMESPACE=kickos::mk64f)

# The PL022 engine over a model of two parts, with the Pico's board rows and its chip select through
# the real GPIO class. gpio/model/ and seam/ are searched first: their accessors call the model. HOST-ONLY:
# spi_host.h, which spi_pl022.cc includes, defines public kos_* names.
kickos_chip_headers(rp2040 picopi armv6m _pico_include _pico_generated)
kickos_add_unit_test(NAME drv_spi_pl022
  SOURCES spi_pl022.cc ${KICKOS_CHIP_HEADERS_picopi}
          "${PROJECT_SOURCE_DIR}/system/driver/front/gpio_front.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/pl022spi/spi_pl022.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/front/spi_front.cc" "${PROJECT_SOURCE_DIR}/user/src/spi_calls.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/system/driver/pl022spi" "${_pico_generated}"
           "${PROJECT_SOURCE_DIR}/tests/unit/common" "${PROJECT_SOURCE_DIR}/arch/arm/chip/rp2040/include"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_spi_pl022 BEFORE PRIVATE "${PROJECT_SOURCE_DIR}/tests/unit/gpio/model"
                           "${CMAKE_CURRENT_SOURCE_DIR}/seam" "${_pico_include}")
target_compile_definitions(drv_spi_pl022 PRIVATE KICKOS_CHIP_NAMESPACE=kickos::rp2040)

# The DW_apb_i2c engine behind the I2C class front, as the CV1800B seats it, over a model of one
# controller driving the shared wire of tests/unit/common and the Milk-V Duo's own board rows. seam/ is
# searched first: its MMIO accessors call the model. HOST-ONLY: dw_i2c_engine.cc defines public kos_*
# names.
kickos_chip_headers(cv1800b milkv-duo rv64imac _duo_include _duo_generated)
kickos_add_unit_test(NAME drv_dw_i2c_engine
  SOURCES dw_i2c_engine.cc dw_i2c/dw_i2c_model.cc ${KICKOS_CHIP_HEADERS_milkv-duo}
          "${PROJECT_SOURCE_DIR}/system/driver/dw_i2c/dw_i2c.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/front/i2c_front.cc" "${PROJECT_SOURCE_DIR}/user/src/i2c_calls.cc"
  INCLUDES "${_duo_generated}" "${PROJECT_SOURCE_DIR}/arch/riscv/chip/cv1800b"
           "${PROJECT_SOURCE_DIR}/system/driver/cv1800b/i2c" "${PROJECT_SOURCE_DIR}/tests/unit/common"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_dw_i2c_engine BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam")
target_compile_definitions(drv_dw_i2c_engine PRIVATE KICKOS_CHIP_NAMESPACE=kickos::cv1800b)

# The DW_apb_ssi engine, as the CV1800B seats it, over a model of two blocks, with the Milk-V Duo's board rows
# and its chip select through the real GPIO class. gpio/model/ and seam/ are searched first: their accessors
# call the model. HOST-ONLY: spi_host.h, which spi_dw_ssi.cc includes, defines public kos_* names.
kickos_add_unit_test(NAME drv_spi_dw_ssi
  SOURCES spi_dw_ssi.cc ${KICKOS_CHIP_HEADERS_milkv-duo}
          "${PROJECT_SOURCE_DIR}/system/driver/front/gpio_front.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/dw_ssi/spi_dw_ssi.cc"
          "${PROJECT_SOURCE_DIR}/system/driver/front/spi_front.cc" "${PROJECT_SOURCE_DIR}/user/src/spi_calls.cc"
  INCLUDES "${_duo_generated}" "${PROJECT_SOURCE_DIR}/arch/riscv/chip/cv1800b"
           "${PROJECT_SOURCE_DIR}/tests/unit/common" "${PROJECT_SOURCE_DIR}/arch/riscv/chip/cv1800b/include"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_spi_dw_ssi BEFORE PRIVATE "${PROJECT_SOURCE_DIR}/tests/unit/gpio/model"
                           "${CMAKE_CURRENT_SOURCE_DIR}/seam" "${_duo_include}")
target_compile_definitions(drv_spi_dw_ssi PRIVATE KICKOS_CHIP_NAMESPACE=kickos::cv1800b)

# The K64F UART backend's close, opens and receive errors over a host buffer for its window, whose
# S1 receive flags clear the way the part clears them (seam/).
# HOST-ONLY: uart_k64_close.cc defines public kos_* names.
kickos_add_unit_test(NAME drv_uart_k64_close
  SOURCES uart_k64_close.cc
          "${PROJECT_SOURCE_DIR}/system/driver/mk64f/uart_k64.cc"
          "${PROJECT_SOURCE_DIR}/arch/arm/chip/mk64f/class/uart_class.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/arch/arm/chip/mk64f"
           "${PROJECT_SOURCE_DIR}/arch/arm/chip/mk64f/class"
           "${PROJECT_SOURCE_DIR}/tests/unit/common"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_uart_k64_close BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam" ${BOARD_ROWS})
target_compile_definitions(drv_uart_k64_close PRIVATE KICKOS_CHIP_NAMESPACE=kickos::boardrows)

# The NS16550 backend's open, transfers and close over a model of the part, as each chip that has one
# seats it. seam/ is searched first: its MMIO accessors call the model.
# HOST-ONLY: uart_ns16550.cc defines public kos_* names.
foreach(_chip IN ITEMS virt_rv64 cv1800b)
  kickos_add_unit_test(NAME drv_uart_ns16550_${_chip}
    SOURCES uart_ns16550.cc
            "${PROJECT_SOURCE_DIR}/system/driver/ns16550/uart_ns16550.cc"
    INCLUDES "${PROJECT_SOURCE_DIR}/arch/riscv/chip/${_chip}"
             "${PROJECT_SOURCE_DIR}/tests/unit/common"
             "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
             "${PROJECT_BINARY_DIR}/generated/include")
  target_include_directories(drv_uart_ns16550_${_chip} BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam" ${BOARD_ROWS})
  target_compile_definitions(drv_uart_ns16550_${_chip} PRIVATE KICKOS_CHIP_NAMESPACE=kickos::boardrows)
endforeach()

# The STM32F411 USART backend's opens, close and receive errors over a model of its status
# register. seam/ is searched first: its MMIO accessors call the model.
# HOST-ONLY: uart_stm32f4.cc defines public kos_* names.
kickos_add_unit_test(NAME drv_uart_stm32f4
  SOURCES uart_stm32f4.cc
          "${PROJECT_SOURCE_DIR}/system/driver/stm32f411/uart_stm32f4.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/arch/arm/chip/stm32f411"
           "${PROJECT_SOURCE_DIR}/tests/unit/common"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_uart_stm32f4 BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam" ${BOARD_ROWS})
target_compile_definitions(drv_uart_stm32f4 PRIVATE KICKOS_CHIP_NAMESPACE=kickos::boardrows)

# The RX72M SCI backend's opens, close and receive errors over a model of its status register.
# seam/ is searched first: its MMIO accessors call the model.
# HOST-ONLY: uart_sci.cc defines public kos_* names.
kickos_add_unit_test(NAME drv_uart_sci
  SOURCES uart_sci.cc
          "${PROJECT_SOURCE_DIR}/system/driver/rx72m/uart_sci.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/arch/rx/chip/rx72m"
           "${PROJECT_SOURCE_DIR}/tests/unit/common"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_uart_sci BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam" ${BOARD_ROWS})
target_compile_definitions(drv_uart_sci PRIVATE KICKOS_CHIP_NAMESPACE=kickos::boardrows)

# The PL011 backend over a model of the part. seam/ is searched first: its MMIO accessors call
# the model. HOST-ONLY: uart_pl011.cc defines public kos_* names.
kickos_add_unit_test(NAME drv_uart_pl011
  SOURCES uart_pl011.cc
          "${PROJECT_SOURCE_DIR}/system/driver/pl011uart/uart_pl011.cc"
  INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/pl011"
           "${PROJECT_SOURCE_DIR}/tests/unit/common"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_uart_pl011 BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam" ${BOARD_ROWS})
target_compile_definitions(drv_uart_pl011 PRIVATE KICKOS_CHIP_NAMESPACE=kickos::boardrows)

# The RT1062 USB controller under the USB CDC class layer, over a model of it, of the memory it masters and of
# its host. seam/ is searched first: its MMIO accessors and its barrier call the model. HOST-ONLY: rt_usb.cc
# defines public kos_* names.
kickos_add_unit_test(NAME drv_rt_usb
  SOURCES rt_usb.cc
  INCLUDES "${PROJECT_SOURCE_DIR}/system/driver/imxrt1062"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_rt_usb BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam")

# The Synopsys OTG engine under the USB CDC class layer, as the CV1800B seats it, over a model of the core
# and of its host. seam/ is searched first: its MMIO accessors call the model.
# HOST-ONLY: dw_otg_console.cc defines public kos_* names.
kickos_add_unit_test(NAME drv_dw_otg_console
  SOURCES dw_otg_console.cc dw_otg/otg_model.cc
          "${PROJECT_SOURCE_DIR}/system/driver/dw_otg/dw_otg.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/system/driver/dw_otg" "${PROJECT_SOURCE_DIR}/arch/riscv/chip/cv1800b"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_dw_otg_console BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam")

# The window a class engine reads for its place, over window_fake.h.
kickos_add_unit_test(NAME drv_device_window
  SOURCES device_window.cc
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")

# The UART class's open and connect, over a board device table, a recording engine and a service of one
# answer. classfront/ holds the board_devices.h the open reads. HOST-ONLY: uart_front.cc defines public
# kos_* names.
kickos_add_unit_test(NAME drv_uart_front
  SOURCES uart_front.cc
          "${PROJECT_SOURCE_DIR}/system/driver/front/uart_front.cc"
          "${PROJECT_SOURCE_DIR}/user/src/uart_calls.cc"
          "${PROJECT_SOURCE_DIR}/user/src/uart_connect.cc"
          "${PROJECT_SOURCE_DIR}/user/src/request.cc"
          "${PROJECT_SOURCE_DIR}/user/src/console_flush.cc"
  INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/classfront"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_compile_definitions(drv_uart_front PRIVATE KICKOS_CHIP_NAMESPACE=kickos::testchip)

# The UART class on a served UART, with no engine in the program, its messages answered by a service of two
# queues. HOST-ONLY: uart_proxy.cc defines public kos_* names.
kickos_add_unit_test(NAME drv_uart_proxy
  SOURCES uart_proxy.cc
          "${PROJECT_SOURCE_DIR}/user/src/uart_calls.cc"
          "${PROJECT_SOURCE_DIR}/user/src/uart_connect.cc"
          "${PROJECT_SOURCE_DIR}/user/src/request.cc"
          "${PROJECT_SOURCE_DIR}/user/src/console_flush.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")

# The driver witness's serve loop over its own two fakes: a reply to a caller whose timed call
# expired is not the driver's failure. HOST-ONLY: serve_reply.cc defines public kos_* names.
kickos_add_unit_test(NAME drv_witness_serve
  SOURCES serve_reply.cc
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")

# The ESP UART family's open, flush and close over a word model of its window (seam/ is searched
# first: its MMIO accessors call the model), once per chip.
# HOST-ONLY: esp_uart_open.cc defines public kos_* names.
foreach(_esp_chip "esp32c6;riscv;esp32c6/uart_c6.cc;1"
                  "esp32;xtensa;esp32/uart_lx6.cc;0")
  list(GET _esp_chip 0 _esp_name)
  list(GET _esp_chip 1 _esp_arch)
  list(GET _esp_chip 2 _esp_open)
  list(GET _esp_chip 3 _esp_c6)
  kickos_add_unit_test(NAME drv_esp_uart_open_${_esp_name} TEST_PREFIX "${_esp_name}."
    SOURCES esp_uart_open.cc "${PROJECT_SOURCE_DIR}/system/driver/espuart/uart_esp.cc"
            "${PROJECT_SOURCE_DIR}/system/driver/${_esp_open}"
    INCLUDES "${PROJECT_SOURCE_DIR}/arch/${_esp_arch}/chip/${_esp_name}"
             "${PROJECT_SOURCE_DIR}/tests/unit/common"
             "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include")
  target_include_directories(drv_esp_uart_open_${_esp_name} BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/seam" ${BOARD_ROWS})
  target_compile_options(drv_esp_uart_open_${_esp_name} PRIVATE
    -include "${CMAKE_CURRENT_SOURCE_DIR}/esp_mmap.h")
  target_compile_definitions(drv_esp_uart_open_${_esp_name} PRIVATE
    KICKOS_TEST_ESP_C6=${_esp_c6} KICKOS_CHIP_NAMESPACE=kickos::boardrows)
endforeach()

# The USB CDC class layer over a recording fake controller.
kickos_add_unit_test(NAME drv_usb_cdc_device
  SOURCES usb_cdc_device.cc
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")

# The RP USB controller alone and under the class layer, over a model of it. seam/ is searched first: its MMIO
# accessors call the model, so a case can act between two register accesses.
kickos_add_unit_test(NAME drv_rp_usb
  SOURCES rp_usb.cc
  INCLUDES "${PROJECT_SOURCE_DIR}/system/driver/rp2xxx"
           "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_include_directories(drv_rp_usb BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam")

# The Ethernet class over the ENET engine and a model of the block, with the facts of each chip that has it.
# HOST-ONLY: eth_enet.cc defines public kos_* names and the accessors of seam/.
foreach(_facts IN ITEMS imx8mp imxrt1062 mk64f)
  set(_regs "${PROJECT_SOURCE_DIR}/arch/arm/chip/${_facts}")
  if(_facts STREQUAL "imx8mp")
    set(_regs "${PROJECT_SOURCE_DIR}/arch/arm64/chip/imx8mp")
  endif()
  kickos_add_unit_test(NAME drv_eth_enet_${_facts}
    SOURCES eth_enet.cc
            "${PROJECT_SOURCE_DIR}/system/driver/front/eth_front.cc"
            "${PROJECT_SOURCE_DIR}/system/driver/front/eth_phy.cc"
            "${PROJECT_SOURCE_DIR}/system/driver/enet/eth_enet.cc"
    INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/enet" "${_regs}"
             "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
             "${PROJECT_SOURCE_DIR}/lib/include" "${PROJECT_BINARY_DIR}/generated/include")
  target_include_directories(drv_eth_enet_${_facts} BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam")
  target_compile_definitions(drv_eth_enet_${_facts} PRIVATE KICKOS_CHIP_NAMESPACE=kickos::testchip
    KICKOS_TEST_PHY_INSIDE=0)
endforeach()

# The same cases over the DesignWare MAC's engine and a model of its block, with the facts of each chip that has it.
foreach(_facts IN ITEMS xmc4800 cv1800b)
  set(_regs "${PROJECT_SOURCE_DIR}/arch/arm/chip/xmc4800")
  set(_phy_inside 0)
  if(_facts STREQUAL "cv1800b")
    set(_regs "${PROJECT_SOURCE_DIR}/arch/riscv/chip/cv1800b")
    set(_phy_inside 1)
  endif()
  kickos_add_unit_test(NAME drv_eth_dw_mac_${_facts}
    SOURCES eth_dw_mac.cc
            "${PROJECT_SOURCE_DIR}/system/driver/front/eth_front.cc"
            "${PROJECT_SOURCE_DIR}/system/driver/front/eth_phy.cc"
            "${PROJECT_SOURCE_DIR}/system/driver/dw_mac/eth_dw_mac.cc"
    INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/enet" "${_regs}"
             "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
             "${PROJECT_SOURCE_DIR}/lib/include" "${PROJECT_BINARY_DIR}/generated/include")
  target_include_directories(drv_eth_dw_mac_${_facts} BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/seam")
  target_compile_definitions(drv_eth_dw_mac_${_facts} PRIVATE KICKOS_CHIP_NAMESPACE=kickos::testchip
    KICKOS_TEST_DW_MAC_CHIP=${_facts} KICKOS_TEST_PHY_INSIDE=${_phy_inside})
endforeach()
