# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A device whose driver is killed with a transfer under way: QEMU's virtio disk, or the CV1800B's DMA
# controller.
set(_dmawit_driver driver.cc)
set(_dmawit_bytes 0x1000)
if(KICKOS_CHIP STREQUAL "virt_arm64")
  set(_dmawit_base 0x0A003000)
elseif(KICKOS_CHIP STREQUAL "virt_rv64")
  set(_dmawit_base 0x10008000)
else()
  set(_dmawit_driver driver_dmac.cc)
  set(_dmawit_base 0x04330000)
  set(_dmawit_bytes 0x10000)
endif()
add_executable(dmawit main.cc)
target_include_directories(dmawit PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
target_compile_definitions(dmawit PRIVATE DMAWIT_DEVICE_BASE=${_dmawit_base}u
                           DMAWIT_DEVICE_BYTES=${_dmawit_bytes}u)
add_executable(dmawit_driver ${_dmawit_driver})
target_link_libraries(dmawit_driver PRIVATE kickos)
add_executable(dmawit_hog hog.cc)
target_link_libraries(dmawit_hog PRIVATE kickos)
kickos_app_system(dmawit COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(dmawit)
