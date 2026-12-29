# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# One task that drives two UARTs itself and waits for both in one call
# (tests/integration/check_uartpair.sh).
add_executable(uartpair main.cc)
kickos_link_class_backends(uartpair uart)
kickos_app_system(uartpair COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(uartpair)
