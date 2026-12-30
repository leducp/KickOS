# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# thread_locals and the libraries under preemption, riding `preempt`.

if(NOT TARGET preempt)
  return()
endif()
kickos_add_boot_test(TARGET preempt SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_preempt.sh")
