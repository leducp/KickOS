# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The stock services a composition names as a program, each an executable of its own.
kickos_class_backend(uart _uart)
if(_uart)
  add_subdirectory(uart)
endif()
if(KICKOS_BUILD_APPS AND KICKOS_AMP_NODE AND KICKOS_AMP_OWN_IMAGE)
  add_subdirectory(amprelay)
endif()
