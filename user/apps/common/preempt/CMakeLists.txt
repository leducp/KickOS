# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

add_executable(preempt main.cc)
kickos_app_system(preempt COMPOSITION system.yaml)
kickos_emit_image(preempt)
