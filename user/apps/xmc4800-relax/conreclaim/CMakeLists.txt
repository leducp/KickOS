# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# XMC4800 console-reclaim test: main prints through testusic, a console driver of its own, has it
# scramble the channel and panics; the panic must still reach the wire. Judged from a silicon capture.
add_executable(testusic testusic.cc)
target_include_directories(testusic PRIVATE "${PROJECT_SOURCE_DIR}/arch/arm/chip/xmc4800")
kickos_link_class_backends(testusic uart)
target_link_libraries(testusic PRIVATE kickos)

add_executable(conreclaim main.cc)
kickos_app_system(conreclaim COMPOSITION system.yaml)
kickos_emit_image(conreclaim)
kickos_app_judge(conreclaim tests/integration/check_conreclaim.sh)
