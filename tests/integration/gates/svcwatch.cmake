# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A server a program writes signals the client that watches its path, riding `svcwatch`.

if(NOT TARGET svcwatch)
  return()
endif()
kickos_add_qemu_test(TARGET svcwatch
  SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_app_arms.sh"
  ARGS svcwatch 8 "failed to start")
