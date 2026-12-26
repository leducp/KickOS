# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Terminal reporting on a published console: one source, three images (kos_panic, an
# illegal instruction through the arch fault reporter, and a shutdown on another task's fault).
# Case 2 traps via __builtin_trap and the published posture is only automatable on the host.
add_executable(pubpanic_fault ../drvdeath/fault.cc)
target_link_libraries(pubpanic_fault PRIVATE kickos)
foreach(_case 1 2 3)
  add_executable(pubpanic${_case} main.cc)
  kickos_app_system(pubpanic${_case} COMPOSITION system.yaml SYSTEM pubpanic_system)
  kickos_emit_image(pubpanic${_case})
  target_compile_definitions(pubpanic${_case} PRIVATE KICKOS_PUBPANIC_CASE=${_case})
endforeach()
