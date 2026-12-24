# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A CMAKE_PROJECT_INCLUDE of the out-of-tree gates: adds oot_provisioning.cc to the example's oot_app,
# so the installed headers are read under the consumer's own compile line. It runs at the end of the
# example's CMakeLists.txt, where the target exists.
foreach(_expect KICKOS_EXPECT_BUDGET_THREADS KICKOS_EXPECT_USER_STACK_SIZE)
  if(NOT ${_expect})
    message(FATAL_ERROR "oot_provisioning.cmake takes -D${_expect}")
  endif()
endforeach()
cmake_language(EVAL CODE "
  cmake_language(DEFER CALL target_sources oot_app PRIVATE [[${CMAKE_CURRENT_LIST_DIR}/oot_provisioning.cc]])
  cmake_language(DEFER CALL target_compile_definitions oot_app PRIVATE
    KICKOS_EXPECT_BUDGET_THREADS=${KICKOS_EXPECT_BUDGET_THREADS}
    KICKOS_EXPECT_USER_STACK_SIZE=${KICKOS_EXPECT_USER_STACK_SIZE})")
