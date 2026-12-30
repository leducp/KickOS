# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

add_executable(ubsanwit main.cc)
target_link_libraries(ubsanwit PRIVATE KickOS::kickos KickOS::system_default)
kickos_emit_image(ubsanwit)
