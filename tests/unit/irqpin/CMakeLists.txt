# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A pin's interrupt line (kernel/irq/irq_pin.cc) from its claim to its holder's death, over the K-seam
# sources at one and at two kernel cores. The chip is a model: pins 3 to 6 and 35 of 40, 35 sharing
# the channel of 3, and 6 raising no interrupt.
foreach(_cores IN ITEMS 1 2)
  set(_posture KICKOS_CHIP_PIN_COUNT=40 "KICKOS_PIN_PRESENT=0x78,0x8," KICKOS_PIN_INTERRUPTS=1
      KICKOS_PIN_CHANNEL_COUNT=6 "KICKOS_PIN_CHANNEL_ROWS={3,3,0},{4,4,0},{5,5,0},{35,3,1}"
      KICKOS_PIN_TRIGGERS=0x11E)
  if(_cores GREATER 1)
    list(APPEND _posture KICKOS_NUM_CORES=2 KICKOS_KERNEL_CORES=2 KICKOS_MULTICORE_MODEL_SHARED=1)
  endif()
  kickos_add_kseam(kickos_kseam_pins_${_cores}
    EXTRA "${PROJECT_SOURCE_DIR}/kernel/irq/irq_pin.cc" pin_model.cc
    INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}"
    POSTURE ${_posture})
  kickos_add_unit_test(NAME irq_pin_${_cores} TEST_PREFIX cores${_cores}. SOURCES irq_pin.cc
    INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}"
    LIBRARIES kickos_kseam_pins_${_cores})
endforeach()
