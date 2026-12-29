# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The SPI class over a bus a program serves, which needs no SPI controller: most boards have no SPI engine.
add_executable(spisvc main.cc)
add_executable(spisvc_server server.cc)
target_link_libraries(spisvc_server PRIVATE kickos)
kickos_app_system(spisvc COMPOSITION system.yaml)
kickos_emit_image(spisvc)
