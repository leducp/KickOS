# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Raw frames echoed by the task that drives the port. The parent builds it on the boards systems/ has a
# composition for.
add_executable(ethecho main.cc)
kickos_link_class_backends(ethecho eth)
kickos_app_system(ethecho COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(ethecho)
