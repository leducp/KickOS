# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Validation for an AMP partition against the chip: its extent, the memory type of the window its
# nodes share, and KICKOS_AMP_USER_SHARE_SIZE, the tasks' share carved from the window's top.
#
# tests/static/check_amp_share.sh drives these functions in script mode, over synthetic values,
# so each refusal stays a function and not an inline block.

# The whole partition lies in one memory of the chip file: MEMORIES is its `name=base:size` list
# (KICKOS_CHIP_MEMORIES). No link sees it, each node's own bounding that node's slice alone.
function(kickos_amp_partition_fit_check)
  set(_one BASE SLICES WINDOW ORIGIN)
  cmake_parse_arguments(AF "" "${_one}" "MEMORIES" ${ARGN})
  math(EXPR _base "${AF_BASE}")
  math(EXPR _end "${_base} + ${AF_SLICES} + ${AF_WINDOW}")
  set(_known "")
  foreach(_memory IN LISTS AF_MEMORIES)
    if(NOT _memory MATCHES "^([^=]+)=([^:]+):(.+)$")
      message(FATAL_ERROR "kickos_amp_partition_fit_check: '${_memory}' is no name=base:size")
    endif()
    set(_name "${CMAKE_MATCH_1}")
    set(_text_base "${CMAKE_MATCH_2}")
    math(EXPR _lo "${CMAKE_MATCH_2}")
    math(EXPR _hi "${CMAKE_MATCH_2} + ${CMAKE_MATCH_3}")
    if(_base GREATER_EQUAL _lo AND _end LESS_EQUAL _hi)
      return()
    endif()
    math(EXPR _text_hi "${_hi}" OUTPUT_FORMAT HEXADECIMAL)
    string(APPEND _known " ${_name} [${_text_base}, ${_text_hi})")
  endforeach()
  math(EXPR _text_lo "${_base}" OUTPUT_FORMAT HEXADECIMAL)
  math(EXPR _text_end "${_end}" OUTPUT_FORMAT HEXADECIMAL)
  message(FATAL_ERROR
    "KickOS: the AMP partition is [${_text_lo}, ${_text_end}), its nodes' slices and the region "
    "every node writes above them, and no memory of the chip holds it:${_known}. A node linked past "
    "the end loads into nothing, or over whatever answers there. Shrink the slices or "
    "KICKOS_AMP_SHARED_SIZE, or move KICKOS_AMP_PARTITION_BASE, in ${AF_ORIGIN}.")
endfunction()

# kickos_amp_window_type(<out> ...): 1 where the window is mapped uncached, 0 where it is cached.
# CORES is the partition's node-to-core map and COHERENT the chip file's count of the cores, from the
# first, that see one memory coherently, or ALL (KICKOS_CHIP_COHERENT_CORES). FORCED asks for uncached
# where the cores do not need it. Refused where a window that must be uncached cannot be mapped so.
function(kickos_amp_window_type out)
  set(_one COHERENT FORCED OWN_IMAGE TRANSLATES MEMORY_TYPE CHIP ORIGIN)
  cmake_parse_arguments(AW "" "${_one}" "CORES" ${ARGN})
  if(NOT AW_COHERENT MATCHES "^(ALL|[1-9][0-9]*)$" OR NOT AW_CORES)
    message(FATAL_ERROR "kickos_amp_window_type needs COHERENT, ALL or a count, and CORES")
  endif()
  set(_why "")
  if(AW_FORCED)
    set(_why "KICKOS_TEST_AMP_WINDOW_UNCACHED asks for it")
  endif()
  if(NOT AW_COHERENT STREQUAL "ALL")
    foreach(_core IN LISTS AW_CORES)
      if(_core GREATER_EQUAL AW_COHERENT)
        string(CONCAT _why "chip '${AW_CHIP}' does not state that core ${_core} sees memory as the "
               "partition's other cores do (its chip file's `cores` smp)")
        break()
      endif()
    endforeach()
  endif()
  if(_why STREQUAL "")
    set(${out} 0 PARENT_SCOPE)
    return()
  endif()
  if(NOT AW_OWN_IMAGE)
    message(FATAL_ERROR
      "KickOS: the window the AMP nodes share must be uncached: ${_why}. Nodes that run one image keep "
      "it in that image's own cached memory. Give each node an image of its own, or drive fewer cores, "
      "in ${AW_ORIGIN}.")
  endif()
  if(NOT AW_TRANSLATES OR NOT AW_MEMORY_TYPE)
    message(FATAL_ERROR
      "KickOS: the window the AMP nodes share must be uncached: ${_why}. This build cannot map it so: "
      "that takes a kernel that translates and page entries that carry a memory type (the chip file's "
      "`memory_type`). A node would read what its own cache kept. Change the partition's cores in "
      "${AW_ORIGIN}.")
  endif()
  set(${out} 1 PARENT_SCOPE)
endfunction()

function(kickos_amp_share_check)
  set(_one SHARE WINDOW ORIGIN)
  cmake_parse_arguments(AS "" "${_one}" "" ${ARGN})
  if(NOT DEFINED AS_WINDOW OR AS_WINDOW STREQUAL "")
    message(FATAL_ERROR "kickos_amp_share_check needs WINDOW")
  endif()
  if(NOT DEFINED AS_SHARE OR AS_SHARE STREQUAL "")
    set(AS_SHARE 0)
  endif()
  math(EXPR _share "${AS_SHARE}")
  math(EXPR _window "${AS_WINDOW}")
  if(_share GREATER_EQUAL _window AND NOT _share EQUAL 0)
    message(FATAL_ERROR
      "KICKOS_AMP_USER_SHARE_SIZE is ${_share} bytes and the region every node writes, "
      "KICKOS_AMP_SHARED_SIZE, is ${_window}. The tasks' share is carved from that region's "
      "top, above the window and the per-node counts the kernel places at its base, "
      "so a share as wide as the region, or past it, leaves the kernel nothing. "
      "Lower it, or raise KICKOS_AMP_SHARED_SIZE, in ${AS_ORIGIN}, and in every node's.")
  endif()
endfunction()

# The share is one region of the build's protection unit: MIN_REGION and POW2 are the chip file's
# region rule, and a MIN_REGION of 0 states no unit to describe.
function(kickos_amp_share_granule_check)
  set(_one SHARE BASE MIN_REGION POW2 ORIGIN)
  cmake_parse_arguments(AG "" "${_one}" "" ${ARGN})
  math(EXPR _share "${AG_SHARE}")
  if(_share EQUAL 0 OR "${AG_MIN_REGION}" STREQUAL "" OR AG_MIN_REGION EQUAL 0)
    return()
  endif()
  math(EXPR _base "${AG_BASE}")
  set(_align "${AG_MIN_REGION}")
  if(AG_POW2)
    set(_align "${_share}")
  endif()
  math(EXPR _whole "${_share} % ${AG_MIN_REGION}")
  math(EXPR _lead "${_base} % ${_align}")
  math(EXPR _pow2 "${_share} & (${_share} - 1)")
  if(NOT _whole EQUAL 0 OR NOT _lead EQUAL 0 OR (AG_POW2 AND NOT _pow2 EQUAL 0))
    message(FATAL_ERROR
      "KICKOS_AMP_USER_SHARE_SIZE is ${_share} bytes at ${AG_BASE}, which no one region of "
      "this build's protection unit describes: its granule is ${AG_MIN_REGION} bytes, and a "
      "region is a power of two on its own alignment where its pow2 flag is 1 (here "
      "${AG_POW2}). Root could not be seated with the share. Size it in ${AG_ORIGIN}, and in "
      "every node's.")
  endif()
endfunction()

# Several kernel instances over one image share its one heap and stdio, while each instance's
# libc locks are its own kernel's, so nothing would serialise them unless every task has an
# address space of its own.
function(kickos_multi_instance_heap_check)
  cmake_parse_arguments(MI "" "MULTI;TRANSLATES;ORIGIN" "" ${ARGN})
  if(MI_MULTI AND NOT MI_TRANSLATES)
    message(FATAL_ERROR
      "KickOS: ${MI_ORIGIN} runs several kernel instances over one image with no address space "
      "between them, so their threads share one heap and one stdio while each instance's libc "
      "locks are its own kernel's: no lock would serialise them. Run one instance "
      "(KICKOS_MULTI_INSTANCE off), or use a translating board, whose tasks each have their own.")
  endif()
endfunction()
