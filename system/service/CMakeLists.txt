# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The stock services a composition names as a program, each an executable of its own.
foreach(_class uart spi i2c)
  kickos_class_backend(${_class} _backend)
  if(_backend)
    add_subdirectory(${_class})
  endif()
endforeach()
get_property(_usbcon_engine GLOBAL PROPERTY KICKOS_USBCON_ENGINE)
if(_usbcon_engine)
  add_subdirectory(usbcon)
endif()
if(KICKOS_BUILD_APPS AND KICKOS_AMP_NODE AND KICKOS_AMP_OWN_IMAGE)
  add_subdirectory(amprelay)
endif()
