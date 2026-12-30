# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# user/src/image_start.cc's kickos_image_crt0 over a header the arm states, where no backend
# translates (the sim's posture), and user/src/program_entry.cc's run of a program's main.
kickos_add_unit_test(NAME image_crt0
  SOURCES image_crt0_test.cc program_run_test.cc "${PROJECT_SOURCE_DIR}/user/src/image_start.cc"
          "${PROJECT_SOURCE_DIR}/user/src/program_entry.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/user/include" "${PROJECT_SOURCE_DIR}/system/include"
           "${PROJECT_SOURCE_DIR}/lib/include" "${PROJECT_BINARY_DIR}/generated/include"
  KERNEL)
set_source_files_properties("${PROJECT_SOURCE_DIR}/user/src/image_start.cc"
  PROPERTIES INCLUDE_DIRECTORIES "${PROJECT_SOURCE_DIR}/tests/unit/libclock/newlib")
