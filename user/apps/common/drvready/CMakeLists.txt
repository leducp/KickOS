# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A console driver that never becomes ready, then one that is ready late (tests/integration/check_drvready.sh).
add_executable(latecon latecon.cc)
kickos_link_class_backends(latecon uart)
target_link_libraries(latecon PRIVATE kickos)

add_executable(drvready main.cc)
kickos_app_system(drvready COMPOSITION system.yaml)
kickos_emit_image(drvready)
kickos_app_judge(drvready tests/integration/check_drvready.sh)
