# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# XMC4800 console DoS probe: the task's entry, holding USIC0 channel 1, reroutes its receive
# interrupt onto the console's service-request node and storms it through the TX FIFO, while a
# thread it spawns heartbeats to show the console surviving.
add_executable(inprstorm main.cc)
kickos_app_system(inprstorm COMPOSITION system.yaml)
kickos_emit_image(inprstorm)
kickos_app_judge(inprstorm tests/integration/check_inprstorm.sh)
target_include_directories(inprstorm PRIVATE "${PROJECT_SOURCE_DIR}/arch/arm/chip/xmc4800")
