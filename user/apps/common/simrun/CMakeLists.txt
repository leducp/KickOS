# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

add_executable(simrun main.cc)
target_link_libraries(simrun PRIVATE KickOS::kickos KickOS::system_default)
kickos_emit_image(simrun)

add_executable(simrun_badwrite badwrite.cc)
target_link_libraries(simrun_badwrite PRIVATE KickOS::kickos KickOS::system_default)
kickos_emit_image(simrun_badwrite)
