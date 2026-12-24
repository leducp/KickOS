# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# CI gate 1: golden-vector encode->decode round-trip. A host program drives the
# pure encoders (include/kickos/trace/record.h, header-only, no KickOS libs);
# kicktrace.py decodes and must match exactly. Host-only (must run on the build
# host), so it is registered on the sim build only.
add_executable(kicktrace_gen_golden gen_golden.cc)
target_compile_options(kicktrace_gen_golden PRIVATE ${KICKOS_WARN_FLAGS})

add_test(
  NAME    telemetry_golden
  COMMAND "${CMAKE_COMMAND}" -E env
          "${PROJECT_SOURCE_DIR}/tests/unit/telemetry/check_golden.py"
          "$<TARGET_FILE:kicktrace_gen_golden>"
          "${PROJECT_SOURCE_DIR}/tools/kicktrace.py")
set_tests_properties(telemetry_golden PROPERTIES TIMEOUT 30 LABELS host)

# Trace names against their authorities: a host program prints the arch numbers of record.h's
# ArchId, and check_idmap.py holds them and the system calls of abi.h to kicktrace.py's names.
add_executable(kicktrace_gen_idmap gen_idmap.cc)
target_compile_options(kicktrace_gen_idmap PRIVATE ${KICKOS_WARN_FLAGS})

add_test(
  NAME    telemetry_idmap
  COMMAND "${CMAKE_COMMAND}" -E env
          "${PROJECT_SOURCE_DIR}/tests/unit/telemetry/check_idmap.py"
          "$<TARGET_FILE:kicktrace_gen_idmap>"
          "${PROJECT_SOURCE_DIR}/tools/kicktrace.py"
          "${PROJECT_SOURCE_DIR}/user/include/kickos/sys/abi.h")
set_tests_properties(telemetry_idmap PROPERTIES TIMEOUT 30 LABELS host)
