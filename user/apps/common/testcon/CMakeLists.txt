# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The sim's console that ends on its own, which the systems of drvdeath and conrestart run.
add_executable(testcon testcon.cc)
target_link_libraries(testcon PRIVATE kickos)
