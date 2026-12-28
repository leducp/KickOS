# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A task waiting on the edges and levels of two pins it drives itself. The parent builds it on the
# boards systems/ has a composition for, which states the two pins; the third is one nobody holds.
set(_pins_qemu-arm64 GPIO0 GPIO1 GPIO5)
set(_pins_frdmk64f PTC2 PTC3 PTC12)
set(_pins_xmc4800-relax P1_1 P1_15 P1_0)
set(_pins_rx72m P07 P05 P03)
set(_pins_esp32c6-wroom GPIO10 GPIO11 GPIO18)
set(_pins_esp32-wroom GPIO18 GPIO19 GPIO21)
set(_pins_f411disco PD13 PD14 PD15)
set(_pins_blackpill PB12 PB13 PB14)
set(_pins_picopi GPIO14 GPIO15 GPIO13)
set(_pins_pizero2350 GPIO17 GPIO27 GPIO22)
set(_pins_due PB25 PB26 PB14)
set(_pins_teensy41 GPIO_B0_02 GPIO_B0_01 GPIO_B0_00)
set(_pins_milkv-duo SD0_PWR_EN SPK_EN SPINOR_MISO)
set(_pins ${_pins_${KICKOS_BOARD}})
if(NOT _pins)
  message(FATAL_ERROR "gpiowatch: systems/${KICKOS_BOARD}.yaml has two pins to name here")
endif()
list(GET _pins 0 _a)
list(GET _pins 1 _b)
list(GET _pins 2 _other)

add_executable(gpiowatch main.cc)
target_compile_definitions(gpiowatch PRIVATE GPIOWATCH_A=KICKOS_PIN_${_a} GPIOWATCH_B=KICKOS_PIN_${_b}
                           GPIOWATCH_OTHER=KICKOS_PIN_${_other})
if(KICKOS_BOARD STREQUAL "qemu-arm64")
  # The PL061 of the emulator raises nothing for a pin that is an output.
  target_compile_definitions(gpiowatch PRIVATE GPIOWATCH_THROUGH_INPUT)
elseif(KICKOS_BOARD STREQUAL "milkv-duo")
  # Its GPIO block raises nothing for a pin that is an output.
  target_compile_definitions(gpiowatch PRIVATE GPIOWATCH_BY_PULL)
endif()
kickos_link_class_backends(gpiowatch gpio)
kickos_app_system(gpiowatch COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(gpiowatch)
kickos_app_judge(gpiowatch tests/integration/check_gpiowatch.sh)
