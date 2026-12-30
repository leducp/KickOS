# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The selftest partials an image's own sets and composition imply, included by
# tests/integration/gates/selftest.cmake.

# <peers> <out>: caller_stack_overlap where the composition declares no peer for the data region.
function(_selftest_derived_partials peers out)
  set(_partials "")
  if(peers LESS 1)
    list(APPEND _partials caller_stack_overlap)
  endif()
  set(${out} "${_partials}" PARENT_SCOPE)
endfunction()
