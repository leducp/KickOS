# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Tasks with a standard output of their own, each a log service a program writes.
add_executable(ownout_logger logger.cc)
target_link_libraries(ownout_logger PRIVATE kickos)
add_executable(ownout_writer writer.cc)
target_link_libraries(ownout_writer PRIVATE kickos)
add_executable(ownout main.cc)
kickos_app_system(ownout COMPOSITION system.yaml)
kickos_emit_image(ownout)
