# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# RX72M LED6 blink over the port window its composition grants, then the write of a task holding
# no window to the MPC, which the RX MPU must refuse. Judged from a silicon capture.
add_executable(rxdrv main.cc)
add_executable(rxdrv_poke poke.cc)
foreach(_t rxdrv rxdrv_poke)
  target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
endforeach()
target_link_libraries(rxdrv_poke PRIVATE kickos)
kickos_link_class_backends(rxdrv gpio)
kickos_app_system(rxdrv COMPOSITION system.yaml)
kickos_emit_image(rxdrv)
kickos_app_judge(rxdrv tests/integration/check_rxdrv.sh)
