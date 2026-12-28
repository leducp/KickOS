# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The SPI class over a bus a program serves, which needs no SPI controller: on most boards the class has
# no engine at all.
add_executable(spisvc main.cc)
kickos_link_class_backends(spisvc spi)
add_executable(spisvc_server server.cc)
target_link_libraries(spisvc_server PRIVATE kickos)
kickos_app_system(spisvc COMPOSITION system.yaml)
kickos_emit_image(spisvc)
