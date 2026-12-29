# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A program that is the console of its system: it opens the board's console UART, serves it, checks the
# rights of its two clients and tells each only what those let it know
# (tests/integration/check_progconsole.sh).
add_executable(progconsole main.cc)
add_executable(progconsole_server server.cc)
target_link_libraries(progconsole_server PRIVATE kickos)
kickos_link_class_backends(progconsole_server uart)
kickos_app_system(progconsole COMPOSITION systems/${KICKOS_BOARD}.yaml)
kickos_emit_image(progconsole)
