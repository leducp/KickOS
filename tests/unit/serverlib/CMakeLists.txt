# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# <kickos/sys/server.h> and <kickos/sys/request.h> over a scripted kernel: what a program that serves a path and
# its clients get from them. HOST-ONLY: server.cc defines public kos_* names.
kickos_add_unit_test(NAME serverlib
  SOURCES server.cc "${PROJECT_SOURCE_DIR}/user/src/server.cc" "${PROJECT_SOURCE_DIR}/user/src/request.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_BINARY_DIR}/generated/include")
target_link_options(serverlib PRIVATE "LINKER:--wrap=exit")
