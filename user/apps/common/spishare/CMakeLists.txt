# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A task on an SPI bus of its own, and a second bus the packaged PL022 service shares between it and three
# others (tests/integration/check_spishare.sh). The image is the task that collects their results.
add_executable(spishare main.cc)
add_executable(spishare_slave slave.cc)
add_executable(spishare_client client.cc)
foreach(_t spishare spishare_slave spishare_client)
  target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
endforeach()
target_link_libraries(spishare_slave PRIVATE kickos)
target_link_libraries(spishare_client PRIVATE kickos)
kickos_link_class_backends(spishare_slave spi)
kickos_app_system(spishare COMPOSITION systems/${KICKOS_CHIP}.yaml)
kickos_emit_image(spishare)
