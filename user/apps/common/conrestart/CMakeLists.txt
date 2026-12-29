# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A console driver that prints at its start, restarted once: the program testcon, ending after two lines.
add_executable(conrestart main.cc)
kickos_app_system(conrestart COMPOSITION system.yaml)
kickos_emit_image(conrestart)
