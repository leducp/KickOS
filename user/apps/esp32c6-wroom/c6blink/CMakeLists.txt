# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# ESP32-C6 GPIO10 blink over the pin bank its composition grants, then the write of a task holding
# no window to the same block, which PMP must refuse. Judged from a silicon capture.
add_executable(c6blink main.cc)
add_executable(c6blink_poke poke.cc)
foreach(_t c6blink c6blink_poke)
  target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
endforeach()
target_link_libraries(c6blink_poke PRIVATE kickos)
kickos_link_class_backends(c6blink gpio)
kickos_app_system(c6blink COMPOSITION system.yaml)
kickos_emit_image(c6blink)
kickos_app_judge(c6blink tests/integration/check_c6blink.sh)
