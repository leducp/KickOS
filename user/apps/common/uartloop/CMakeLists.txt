# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The uart program over a loopback UART of the sim, whose wire is the host's standard output, and its
# client (tests/integration/check_sim_uartloop.sh).
add_executable(uartloop main.cc)
kickos_app_system(uartloop COMPOSITION system.yaml)
kickos_emit_image(uartloop)
