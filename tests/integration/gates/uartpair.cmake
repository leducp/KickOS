# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# One task over two UARTs, riding `uartpair`.

if(NOT TARGET uartpair)
  return()
endif()
add_test(NAME sim_uartpair
  COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_uartpair.sh" "$<TARGET_FILE:uartpair>")
set_tests_properties(sim_uartpair PROPERTIES TIMEOUT 60)
