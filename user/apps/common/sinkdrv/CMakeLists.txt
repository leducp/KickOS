# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The console over no device that the systems of reclaimwit and initdemo declare: whichever comes first adds this
# directory, since a build with neither has no system to link it.
add_executable(appsink appsink.cc)
target_link_libraries(appsink PRIVATE kickos)
