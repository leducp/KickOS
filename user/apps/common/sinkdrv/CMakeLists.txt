# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The console over no device that the systems of reclaimwit and initdemo declare. Only a system links a
# program, so a preset with neither builds none.
add_executable(appsink EXCLUDE_FROM_ALL appsink.cc)
target_link_libraries(appsink PRIVATE kickos)
