# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# No FP or vector instruction in any image's kernel text but the switcher's own, on armv7m and
# x86_64 (tests/static/check_image_rules.sh).

set(_kfp_rule "")
if(KICKOS_ARCH STREQUAL "armv7m")
  set(_kfp_rule armv7m_kernel_fp)
elseif(KICKOS_ARCH STREQUAL "x86_64")
  set(_kfp_rule x86_64_kernel_vec)
else()
  return()
endif()
get_property(_kfp_images GLOBAL PROPERTY KICKOS_EMITTED_IMAGES)
if(NOT _kfp_images)
  message(FATAL_ERROR "${_kfp_rule}: this configure emits no image to read")
endif()
foreach(_img IN LISTS _kfp_images)
  kickos_image_rule(${_kfp_rule} ${_img})
endforeach()
