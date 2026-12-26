# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The rules a program's header and declarations are held to when a system is linked
# (<kickos/sys/image_rules.def>), one case per refusal and at both word sizes: as C++, and through
# the reader of linked images the build runs (tools/image_check.py).
add_test(NAME image_check_reader
         COMMAND python3 -B "${CMAKE_CURRENT_SOURCE_DIR}/test_image_check.py")
set_tests_properties(image_check_reader PROPERTIES TIMEOUT 60 LABELS host)
if(KICKOS_BUILD_UNIT_TESTS)
  kickos_add_unit_test(NAME image_rules TEST_PREFIX rules_
    SOURCES image_rules_test.cc INCLUDES "${PROJECT_SOURCE_DIR}/user/include")
endif()
