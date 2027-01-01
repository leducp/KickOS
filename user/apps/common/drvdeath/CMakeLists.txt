# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Console reclaim on driver death, against the console program testcon, in three systems: it ends after a
# line, before it receives, and with a thread still holding the console's registers
# (tests/integration/check_sim_drvdeath.sh).
add_executable(drvdeath_fault fault.cc)
target_link_libraries(drvdeath_fault PRIVATE kickos)
foreach(_form IN ITEMS "" _unserved _held)
  set(_held 0)
  set(_main main.cc)
  if(_form STREQUAL "_held")
    set(_held 1)
  elseif(_form STREQUAL "_unserved")
    set(_main unserved.cc)
  endif()
  add_executable(drvdeath${_form} ${_main})
  target_include_directories(drvdeath${_form} PRIVATE "${PROJECT_SOURCE_DIR}/user/apps/common/include")
  target_compile_definitions(drvdeath${_form} PRIVATE DRVDEATH_HELD=${_held})
  kickos_app_system(drvdeath${_form} COMPOSITION system${_form}.yaml)
  kickos_emit_image(drvdeath${_form})
endforeach()
