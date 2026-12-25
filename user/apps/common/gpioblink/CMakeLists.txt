# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The board's /dev/gpio0 driven through the GPIO class. The parent builds it on the boards systems/
# has a composition for.
add_executable(gpioblink main.cc)
kickos_link_class_backends(gpioblink gpio)
kickos_app_system(gpioblink COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(gpioblink)
kickos_app_judge(gpioblink tests/integration/check_gpioblink.sh)
