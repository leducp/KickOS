# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# End-to-end buffered-UART exercise against the packaged two-thread simuart its composition
# names. The loopback "device" it drives is the host wire (see
# tests/integration/check_sim_uartloop.sh).
add_executable(uartloop main.cc)
kickos_link_class_backends(uartloop uart)
kickos_app_system(uartloop COMPOSITION system.yaml)
kickos_emit_image(uartloop)

# The same app with simuart listed under main's `drivers`.
add_executable(uartloop_intask main.cc)
kickos_link_class_backends(uartloop_intask uart)
kickos_app_system(uartloop_intask COMPOSITION system_intask.yaml)
kickos_emit_image(uartloop_intask)
