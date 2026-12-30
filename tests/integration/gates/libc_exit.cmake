# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The libc exit-path gate riding `libc_exit` and `libc_exit_abort`, through one script on the
# host and on every emulated board.

if(NOT TARGET libc_exit)
  return()
endif()
set(_libc_exit_args --atexit)
kickos_app_judge(libc_exit tests/integration/check_libc_exit.sh ARGS ${_libc_exit_args})

set(_libc_exit_script "${PROJECT_SOURCE_DIR}/tests/integration/check_libc_exit.sh")

kickos_add_boot_test(TARGET libc_exit SCRIPT "${_libc_exit_script}" ARGS ${_libc_exit_args})

kickos_app_judge(libc_exit_abort tests/integration/check_libc_exit.sh ARGS --abort)
kickos_add_boot_test(TARGET libc_exit_abort SCRIPT "${_libc_exit_script}" ARGS --abort)
