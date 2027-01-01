# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A console driver that prints at its start, restarted once, then gone for good
# (tests/integration/check_conrestart.sh).
add_executable(condrv condrv.cc)
kickos_link_class_backends(condrv uart)
target_link_libraries(condrv PRIVATE kickos)

add_executable(conrestart_plain plain.cc)
target_link_libraries(conrestart_plain PRIVATE kickos)

add_executable(conrestart main.cc)
kickos_app_system(conrestart COMPOSITION system.yaml)
kickos_emit_image(conrestart)
