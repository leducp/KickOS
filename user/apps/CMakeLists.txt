# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The headers the test apps share, <kickos/apps/*.h>.
include_directories("${PROJECT_SOURCE_DIR}/user/apps/common/include")

# kickos_app_system(<app> COMPOSITION <file> [SYSTEM <system>])
# kickos_app_system(<app> PARTITION <node0> <node1>... [SYSTEM <system>])
# kickos_app_system(<app> DEFAULT [SYSTEM <system>])
#   Links <app> against KickOS::kickos and the system composed from <file>, or from this build's
#   node of the partition the node compositions state, each relative to the app's sources, or
#   from the board's default composition with its `program: main` bound to <app>. Images naming
#   one SYSTEM share it. The root CMakeLists.txt composes every system once the manifest is
#   written, which is after this tree.
function(kickos_app_system app)
  cmake_parse_arguments(KAS "DEFAULT" "SYSTEM;COMPOSITION" "PARTITION" ${ARGN})
  set(_forms 0)
  foreach(_form IN ITEMS KAS_DEFAULT KAS_COMPOSITION KAS_PARTITION)
    if(${_form})
      math(EXPR _forms "${_forms} + 1")
    endif()
  endforeach()
  if(KAS_UNPARSED_ARGUMENTS OR NOT _forms EQUAL 1)
    message(FATAL_ERROR "kickos_app_system(${app}): takes COMPOSITION <file>, PARTITION <node0> "
      "<node1>... or DEFAULT, then [SYSTEM <system>], not '${ARGN}'")
  endif()
  set(_system ${app}_system)
  if(KAS_SYSTEM)
    set(_system ${KAS_SYSTEM})
  endif()
  set(_composition "")
  foreach(_named IN LISTS KAS_COMPOSITION KAS_PARTITION)
    get_filename_component(_one "${_named}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    if(NOT EXISTS "${_one}")
      message(FATAL_ERROR "kickos_app_system(${app}): no composition at ${_one}")
    endif()
    list(APPEND _composition "${_one}")
  endforeach()
  if(KAS_PARTITION)
    list(PREPEND _composition PARTITION)
  endif()
  if(KAS_DEFAULT)
    set(_composition "${PROJECT_BINARY_DIR}/export/boards/${KICKOS_BOARD}/composition.yaml"
                     DEFAULT ${app})
  endif()
  get_property(_known GLOBAL PROPERTY KICKOS_APP_SYSTEMS)
  if(_system IN_LIST _known)
    get_property(_was GLOBAL PROPERTY KICKOS_APP_SYSTEM_${_system})
    if(NOT _was STREQUAL _composition)
      message(FATAL_ERROR "kickos_app_system(${app}): the system ${_system} is ${_was} already, "
        "not ${_composition}")
    endif()
  else()
    set_property(GLOBAL APPEND PROPERTY KICKOS_APP_SYSTEMS ${_system})
    set_property(GLOBAL PROPERTY KICKOS_APP_SYSTEM_${_system} "${_composition}")
  endif()
  # The DEFAULT binding links the system into <app> itself.
  if(NOT KAS_DEFAULT)
    target_link_libraries(${app} PRIVATE KickOS::kickos ${_system})
  endif()
  set_target_properties(${app} PROPERTIES KICKOS_APP_SYSTEM ${_system})
endfunction()

# kickos_app_partition(<app> <node0> <node1>...)
#   Links <app>, the image of every node of an own-image partition, against this node's of the
#   compositions. Node 0's build gets the target amp_partition_<app>, which builds the other nodes'
#   images and merges all of them into kickos-partition-<app>.elf.
function(kickos_app_partition app)
  kickos_app_system(${app} PARTITION ${ARGN})
  if(NOT KICKOS_AMP_NODE_ID EQUAL 0)
    return()
  endif()
  set(_peers "")
  math(EXPR _last "${KICKOS_AMP_NODES} - 1")
  foreach(_node RANGE 1 ${_last})
    list(APPEND _peers ${app})
  endforeach()
  set(_artefact "${PROJECT_BINARY_DIR}/kickos-partition-${app}.elf")
  add_custom_command(OUTPUT "${_artefact}"
    COMMAND "${PROJECT_SOURCE_DIR}/tools/amp/build-partition.sh"
            "${CMAKE_COMMAND}" "${CMAKE_GENERATOR}" "${PROJECT_SOURCE_DIR}"
            "${PROJECT_BINARY_DIR}/amp-peers-${app}"
            "${CMAKE_OBJCOPY}" "${CMAKE_LINKER}" "${CMAKE_READELF}" "${CMAKE_OBJDUMP}"
            "${CMAKE_TOOLCHAIN_FILE}" "${CMAKE_BUILD_TYPE}"
            "${_artefact}" "${KICKOS_BOARD}" "${KICKOS_CONFIG_VARIANT}"
            "$<TARGET_FILE:${app}>" ${_peers}
    DEPENDS ${app}
    COMMENT "assembling the partition of ${app}" VERBATIM)
  add_custom_target(amp_partition_${app} DEPENDS "${_artefact}")
endfunction()

# kickos_app_board_system(<app> [<form>])
#   Composes <app> from its systems/<board><form>.yaml. In a pair of own images it is the program of
#   node 1, of systems/<board>/<variant>/node1<form>.yaml, and node 0 writes what it prints.
function(kickos_app_board_system app)
  if(NOT KICKOS_AMP_NODE)
    kickos_app_system(${app} COMPOSITION systems/${KICKOS_BOARD}${ARGN}.yaml)
    return()
  endif()
  set(_pair "systems/${KICKOS_BOARD}/${KICKOS_CONFIG_VARIANT}")
  kickos_app_partition(${app} "${PROJECT_SOURCE_DIR}/user/apps/common/ampping/${_pair}/relay0.yaml"
                       ${_pair}/node1${ARGN}.yaml)
endfunction()

# kickos_app_has_system(<out> <dir> [<form>])
#   ON where kickos_app_board_system has a composition for the app in <dir>.
function(kickos_app_has_system out dir)
  set(_file "${dir}/systems/${KICKOS_BOARD}${ARGN}.yaml")
  if(KICKOS_AMP_NODE)
    set(_file "${dir}/systems/${KICKOS_BOARD}/${KICKOS_CONFIG_VARIANT}/node1${ARGN}.yaml")
  endif()
  set(${out} OFF PARENT_SCOPE)
  if(EXISTS "${_file}")
    set(${out} ON PARENT_SCOPE)
  endif()
endfunction()

# kickos_app_ram(<out> <bytes> [<lead>])
#   Sets <out> to <lead> and `ram_bytes: <bytes>`, the budget a composition states for a task that
#   calls kos_ram_alloc, or to nothing where the board translates: there a block is whole pages and
#   the default bounds no task.
function(kickos_app_ram out bytes)
  set(_text "")
  if(NOT KICKOS_HAVE_ASPACE)
    set(_text "${ARGN}ram_bytes: ${bytes}")
  endif()
  set(${out} "${_text}" PARENT_SCOPE)
endfunction()

# kickos_app_default_ram(<app> <bytes> [TASKS <file>])
#   Composes <app> as the board's default composition does, its main holding <bytes> of
#   `ram_bytes` where the board does not translate, with the tasks <file> lists after main,
#   configured as the composition is.
function(kickos_app_default_ram app bytes)
  cmake_parse_arguments(KAR "" "TASKS" "" ${ARGN})
  if(KAR_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "kickos_app_default_ram(${app}): unexpected ${KAR_UNPARSED_ARGUMENTS}")
  endif()
  set(_source "${PROJECT_SOURCE_DIR}/boards/${KICKOS_BOARD}/composition.yaml")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_source}")
  file(READ "${_source}" _text)
  kickos_app_ram(_ram ${bytes})
  if(_ram)
    set(_main "\n    program: main\n")
    string(FIND "${_text}" "${_main}" _at)
    if(_at EQUAL -1 OR _text MATCHES "\n    budgets:")
      message(FATAL_ERROR "kickos_app_default_ram(${app}): boards/${KICKOS_BOARD}/composition.yaml "
        "runs no program main, or states budgets of its own")
    endif()
    string(REPLACE "${_main}" "${_main}    budgets: { ${_ram} }\n" _text "${_text}")
  endif()
  if(KAR_TASKS)
    set(_tasks "${CMAKE_CURRENT_SOURCE_DIR}/${KAR_TASKS}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_tasks}")
    file(READ "${_tasks}" _more)
    string(APPEND _text "${_more}")
  endif()
  set(_out "${CMAKE_CURRENT_BINARY_DIR}/${app}.yaml")
  file(CONFIGURE OUTPUT "${_out}" CONTENT "${_text}" @ONLY)
  kickos_app_system(${app} COMPOSITION "${_out}")
endfunction()

# kickos_app_judge(<image> <judge> [ARGS <arg>...] [WINDOW <seconds>])
#   Names the gate script, relative to the tree, that judges a silicon capture of <image> as
#   tools/bench/bench.sh's JUDGE, and the arguments it takes after `<build> <tree> cmake`. The
#   judge and its arguments are the third and fourth fields of the image's row in
#   kickos-images.txt, which `LIST_IMAGES=1 tools/bench/bench.sh <board>` prints. WINDOW is the
#   capture window an image whose run outlasts a board's default needs, the fifth field, which
#   bench.sh takes as CAP_SECS unless its caller set one.
function(kickos_app_judge image judge)
  cmake_parse_arguments(KAJ "" "WINDOW" "ARGS" ${ARGN})
  if(KAJ_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "kickos_app_judge(${image}): unexpected ${KAJ_UNPARSED_ARGUMENTS}")
  endif()
  if(NOT TARGET ${image})
    message(FATAL_ERROR "kickos_app_judge(${image}): no such image")
  endif()
  if(NOT EXISTS "${PROJECT_SOURCE_DIR}/${judge}")
    message(FATAL_ERROR "kickos_app_judge(${image}): no gate script at ${judge}")
  endif()
  get_target_property(_judge ${image} KICKOS_IMAGE_JUDGE)
  if(_judge)
    message(FATAL_ERROR "kickos_app_judge(${image}): already ${_judge}")
  endif()
  if(DEFINED KAJ_WINDOW AND NOT KAJ_WINDOW MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "kickos_app_judge(${image}): WINDOW ${KAJ_WINDOW} is not in seconds")
  endif()
  set_target_properties(${image} PROPERTIES KICKOS_IMAGE_JUDGE "${judge}"
                                            KICKOS_IMAGE_JUDGE_ARGS "${KAJ_ARGS}"
                                            KICKOS_IMAGE_CAPTURE_SECS "${KAJ_WINDOW}")
endfunction()

# This tree's posture for its own apps, which an out-of-tree app does not get. gcc 15 defaults
# to gnu23, which accepts bool, static_assert, alignas and nullptr, so an unpinned C app stops
# witnessing the C contract it exists for.
add_compile_options(${KICKOS_WARN_FLAGS})
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# Board-agnostic and multi-board apps.
add_subdirectory(common)

# Board-specific apps: the directory IS the board gate. Boards without a
# per-board app subdir (sim, qemu, microbit, qemu-riscv, picopi, blackpill,
# due, ...) simply skip; add_subdirectory on a missing dir is a hard error.
if(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_BOARD}")
  add_subdirectory("${KICKOS_BOARD}")
endif()

# Every image of these apps ends in the chip's bootloader, so a bench flashes the next one with no
# button press; an app outside this tree keeps its own ending.
if(KICKOS_BOOTLOADER_ENTRY)
  add_subdirectory(ending)
  get_property(_kos_images GLOBAL PROPERTY KICKOS_EMITTED_IMAGES)
  foreach(_kos_image IN LISTS _kos_images)
    get_target_property(_kos_dir ${_kos_image} SOURCE_DIR)
    string(FIND "${_kos_dir}/" "${CMAKE_CURRENT_SOURCE_DIR}/" _kos_at)
    if(_kos_at EQUAL 0)
      target_link_libraries(${_kos_image} PRIVATE kickos_apps_bootloader)
    endif()
  endforeach()
endif()
