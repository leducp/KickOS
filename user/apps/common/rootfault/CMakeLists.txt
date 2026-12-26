# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

add_executable(rootfault main.cc)
kickos_app_default_ram(rootfault 4096)
kickos_emit_image(rootfault)
