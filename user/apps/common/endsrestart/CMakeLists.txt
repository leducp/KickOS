# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The task `ends` names, started again after each fault until it returns 0.
add_executable(endsrestart main.cc)
kickos_app_system(endsrestart COMPOSITION system.yaml)
kickos_emit_image(endsrestart)
