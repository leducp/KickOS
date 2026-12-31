# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A list: on a split board these have to reach EVERY image, or the parts get different
# suites.
set(_selftest_defs "")

# The chip file's region rule, unset on the sim, whose granule is the host page.
if(DEFINED KICKOS_CHIP_REGION_GRANULE)
  list(APPEND _selftest_defs
    KICKOS_MPU_MIN_REGION_CFG=${KICKOS_CHIP_REGION_GRANULE}
    KICKOS_MPU_REGION_POW2_CFG=${KICKOS_CHIP_REGION_POW2})
endif()

# A device the kernel never drives on each translating machine, which window_addr and window_get
# map at the address the kernel chooses: the PL031 RTC, the goldfish RTC and the HPET.
if(KICKOS_CHIP STREQUAL "virt_arm64")
  set(_selftest_spare_dev 0x09010000)
elseif(KICKOS_CHIP STREQUAL "virt_rv64")
  set(_selftest_spare_dev 0x00101000)
elseif(KICKOS_CHIP STREQUAL "q35")
  set(_selftest_spare_dev 0xFED00000)
endif()
if(DEFINED _selftest_spare_dev)
  list(APPEND _selftest_defs KICKOS_SELFTEST_SPARE_DEV=${_selftest_spare_dev})
endif()
if(DEFINED KICKOS_BOARD_CONSOLE_BASE)
  list(APPEND _selftest_defs KICKOS_BOARD_CONSOLE_BASE=${KICKOS_BOARD_CONSOLE_BASE})
endif()
# A block the kernel owns for life inside an aperture, a device window over which grant_reserved
# asks a spawn for.
if(DEFINED KICKOS_CHIP_RESERVED_IN_APERTURE0)
  list(GET KICKOS_CHIP_RESERVED_IN_APERTURE0 0 _selftest_reserved_base)
  list(GET KICKOS_CHIP_RESERVED_IN_APERTURE0 1 _selftest_reserved_size)
  list(APPEND _selftest_defs KICKOS_SELFTEST_RESERVED_BASE=${_selftest_reserved_base}
                             KICKOS_SELFTEST_RESERVED_SIZE=${_selftest_reserved_size})
endif()
# The blocks that remap or rewrite the flash task code runs from, which grant_reserved asks a
# spawn for, and the answer each gets.
include("${CMAKE_CURRENT_SOURCE_DIR}/code_map.cmake")
kickos_code_map("${KICKOS_CHIP}" _selftest_code_map _selftest_code_map_answers)
if(_selftest_code_map)
  list(APPEND _selftest_defs "KICKOS_SELFTEST_CODE_MAP_BLOCKS=${_selftest_code_map}"
                             "KICKOS_SELFTEST_CODE_MAP_ANSWERS=${_selftest_code_map_answers}")
endif()
# The device the held half of periph_reg_write_unheld takes on a QEMU `virt` chip, where the
# discovery mints no window: the RTC, which no task of the suite holds, as the generated
# chip_layout.h places it.
if(KICKOS_CHIP MATCHES "^virt_(arm64|rv64)$")
  list(APPEND _selftest_defs KICKOS_SELFTEST_PERIPH_BASE=KICKOS_LAYOUT_RTC_BASE
                             KICKOS_SELFTEST_PERIPH_SIZE=KICKOS_LAYOUT_RTC_SIZE)
endif()
# A region chip's first bus aperture, where the device window discoveries start, and its first
# bus master.
if(NOT KICKOS_CHIP_TRANSLATES)
  if(DEFINED KICKOS_CHIP_APERTURE0)
    list(GET KICKOS_CHIP_APERTURE0 0 _selftest_aperture_base)
    list(APPEND _selftest_defs KICKOS_SELFTEST_DEV_BASE=${_selftest_aperture_base})
  endif()
  if(DEFINED KICKOS_CHIP_BUS_MASTER0)
    list(GET KICKOS_CHIP_BUS_MASTER0 0 _selftest_bus_master_base)
    list(APPEND _selftest_defs KICKOS_SELFTEST_REGION_BUS_MASTER=${_selftest_bus_master_base})
    # Its bus gate opens nothing to the bus masters, so the kernel refuses every one's window.
    if(KICKOS_CHIP_SILENT_BUS_GATE)
      list(APPEND _selftest_defs KICKOS_SELFTEST_BUS_MASTER_REFUSED=1)
    endif()
  endif()
endif()
# Every address of an emulated machine's apertures answers a load.
if(NOT "${KICKOS_QEMU_MACHINE}" STREQUAL "")
  list(APPEND _selftest_defs KICKOS_SELFTEST_EMULATED=1)
endif()
# The default stack size, below which the stack arms find a thread's guard.
list(APPEND _selftest_defs KICKOS_SELFTEST_USER_STACK_SIZE=${KICKOS_USER_STACK_SIZE})
# el0_control_bits' PACGA probe needs a core with pointer authentication, which the board's own
# is not: a preset that names a core in its place names one that has it.
if("${KICKOS_QEMU_CPU}" STREQUAL "")
  list(APPEND _selftest_defs KICKOS_SELFTEST_E0_PAUTH=0)
else()
  list(APPEND _selftest_defs KICKOS_SELFTEST_E0_PAUTH=1)
endif()
# The core has user-level trap CSRs, which a switch clears (arch/riscv/rv32imac/switch.S).
if(KICKOS_CHIP STREQUAL "esp32c6")
  list(APPEND _selftest_defs KICKOS_SELFTEST_U_TRAP_CSRS=1)
else()
  list(APPEND _selftest_defs KICKOS_SELFTEST_U_TRAP_CSRS=0)
endif()
# The kernel tests a thread's own stack pointer before it enters or saves the thread, and stops the
# one whose pointer is off its stack. A stack limit register faults the move first, so there the arm
# would show a plain fault.
if(KICKOS_ARCH MATCHES "^(rv32imac|rxv3)$"
   OR (KICKOS_ARCH MATCHES "^armv[67]m$" AND KICKOS_KERNEL_STACKS AND NOT KICKOS_HAVE_STACK_LIMIT))
  list(APPEND _selftest_defs KICKOS_SELFTEST_WILD_SP=1)
else()
  list(APPEND _selftest_defs KICKOS_SELFTEST_WILD_SP=0)
endif()
# A bus master no driver of the selftest's composition holds: virtio-mmio slots 0 to 7.
if(KICKOS_CHIP STREQUAL "virt_arm64")
  list(APPEND _selftest_defs KICKOS_SELFTEST_BUS_MASTER_DEV=0x0A000000)
endif()
# A device no composition names, which the locked PMP entries of a node other than node 0 close:
# virtio-mmio slot 7.
if(KICKOS_CHIP STREQUAL "virt_rv64" AND KICKOS_AMP_NODE AND KICKOS_AMP_OWN_IMAGE AND NOT KICKOS_AMP_NODE_ID EQUAL 0)
  list(APPEND _selftest_defs KICKOS_SELFTEST_CLOSED_DEV=0x10008000)
endif()

# main.cc cuts the registration list into contiguous REGIONS. An image carries a contiguous
# RUN of them and elides the rest, so the arms are partitioned between the images and still
# run in the order one image would run them in. main.cc refuses a build whose count differs
# from the one stated here, because a region no image carries runs nowhere and no plan check
# can see it.
set(_selftest_regions 9)

# The images this board ships, as the first region of each: image i carries its first region up
# to the next image's first less one, so the images are contiguous, in order, and cover every
# region once. Order across images does not matter, each one initialising the board and running
# its own arms alone.
#
# A per-board property, not a fleet one, and the binding budget is a different one on each of them:
# the 256 KiB pow2 PMP code window (`_code_size` in
# arch/riscv/chip/esp32c6/esp32c6.ld) on an enforcing ESP32-C6, whose next step up would take 256
# KiB straight off the thread arena, the node slices on the ESP32-C6's own-image AMP
# partition, and the arena that follows .bss on nrf51. None of these is a number the build can
# read back from the board, so the cut is stated here and nowhere else: the chip, KICKOS_HAVE_MPU
# and KICKOS_AMP_OWN_IMAGE come from the board's own config, and every gate takes
# the image list and each image's arm count off the targets below rather than restating either.
set(_selftest_firsts 1)
if(KICKOS_CHIP STREQUAL "nrf51")
  set(_selftest_firsts 1 2 5 6 7 8 9)
elseif(KICKOS_CHIP STREQUAL "esp32c6" AND (KICKOS_HAVE_MPU OR KICKOS_AMP_OWN_IMAGE))
  set(_selftest_firsts 1 4 6 7)
endif()
set(_selftest_bound "")
set(_selftest_prev 0)
foreach(_first IN LISTS _selftest_firsts)
  if(NOT _first GREATER _selftest_prev OR _first GREATER _selftest_regions)
    message(FATAL_ERROR
      "selftest: the images' first regions ${_selftest_firsts} must rise from 1 within the "
      "${_selftest_regions} region(s) main.cc cuts, or an image would carry no region at all, "
      "plan zero arms and pass.")
  endif()
  if(_selftest_prev GREATER 0)
    math(EXPR _last "${_first} - 1")
    list(APPEND _selftest_bound "${_selftest_prev}-${_last}")
  endif()
  set(_selftest_prev ${_first})
endforeach()
list(GET _selftest_firsts 0 _selftest_first)
if(NOT _selftest_first EQUAL 1)
  message(FATAL_ERROR "selftest: the first image must start at region 1, not ${_selftest_first}")
endif()
list(APPEND _selftest_bound "${_selftest_prev}-${_selftest_regions}")

# The suite runs under the kernel's console and under each console that consoles.cmake gives this board, each
# as its own run of images. An AMP node runs it under the kernel's console, as this node of a partition whose
# other nodes run ampecho, or as the shared image's one composition.
set(_selftest_consoles "")
include("${CMAKE_CURRENT_SOURCE_DIR}/consoles.cmake")
foreach(_row IN LISTS _selftest_console_rows)
  string(REPLACE "|" ";" _row "${_row}")
  list(POP_FRONT _row _console)
  get_filename_component(_driver "${_console}" NAME)
  if(KICKOS_AMP_NODE OR NOT _console STREQUAL "${KICKOS_BOARD}/${_driver}")
    continue()
  endif()
  if(_driver STREQUAL "uart")
    list(APPEND _row "args: [/dev/uart0, /svc/console]" "watches: [/dev/uart0]")
  endif()
  list(APPEND _selftest_consoles ${_driver})
  set(_console "${_driver}")
  set(_console_task "")
  set(_console_top "")
  foreach(_key IN LISTS _row)
    if(_key MATCHES "^\\^(.*)$")
      string(APPEND _console_top "${CMAKE_MATCH_1}\n")
    else()
      string(APPEND _console_task "    ${_key}\n")
    endif()
  endforeach()
  configure_file(console.yaml.in "${CMAKE_CURRENT_BINARY_DIR}/consoles/${_driver}.yaml" @ONLY)
endforeach()
set(_selftest_amp_dir "systems/${KICKOS_BOARD}/${KICKOS_CONFIG_VARIANT}")
set(_selftest_partition "")
if(KICKOS_AMP_NODE AND KICKOS_AMP_OWN_IMAGE)
  math(EXPR _selftest_last_node "${KICKOS_AMP_NODES} - 1")
  foreach(_node RANGE 0 ${_selftest_last_node})
    if(_node EQUAL KICKOS_AMP_NODE_ID)
      list(APPEND _selftest_partition "${_selftest_amp_dir}/node${_node}.yaml")
    else()
      list(APPEND _selftest_partition "${_selftest_amp_dir}/echo${_node}.yaml")
    endif()
  endforeach()
endif()
# The composition a board variant runs the suite as where it is not system.yaml, as
# <board>/<variant>=<composition>. A console's composition takes main's `budgets` and `caps`
# from it.
set(_selftest_cases microbit/base=system_small.yaml
    esp32c6-wroom/base=systems/esp32c6-wroom/system.yaml
    esp32c6-wroom/flat=systems/esp32c6-wroom/system.yaml)
set(_selftest_case system.yaml)
foreach(_row IN LISTS _selftest_cases)
  string(REPLACE "=" ";" _row "${_row}")
  list(GET _row 0 _variant)
  if(_variant STREQUAL "${KICKOS_BOARD}/${KICKOS_CONFIG_VARIANT}")
    list(GET _row 1 _selftest_case)
  endif()
endforeach()
# task_exit_member_exit creates two endpoints of main's own beside each one main holds: every
# crossing the partition names and, under a console driver, the console's.
set(_selftest_main_endpoints ${KICKOS_AMP_PORT_COUNT})
if(_selftest_consoles)
  math(EXPR _selftest_main_endpoints "${_selftest_main_endpoints} + 1")
endif()
math(EXPR _selftest_endpoint_peak "${_selftest_main_endpoints} + 2")
set(_selftest_images "")
set(_selftest_region_lo "")
set(_selftest_region_hi "")
set(_selftest_image_console "")
foreach(_console kernel ${_selftest_consoles})
  set(_console_img selftest)
  if(NOT _console STREQUAL "kernel")
    set(_console_img selftest_${_console})
  endif()
  set(_part 0)
  foreach(_run IN LISTS _selftest_bound)
    math(EXPR _part "${_part} + 1")
    string(REPLACE "-" ";" _run "${_run}")
    list(GET _run 0 _part_lo)
    list(GET _run 1 _part_hi)
    set(_part_img "${_console_img}_p${_part}")
    if(_part EQUAL 1)
      set(_part_img ${_console_img})
    endif()
    list(APPEND _selftest_images ${_part_img})
    list(APPEND _selftest_region_lo ${_part_lo})
    list(APPEND _selftest_region_hi ${_part_hi})
    list(APPEND _selftest_image_console ${_console})
  endforeach()
endforeach()
list(LENGTH _selftest_bound _selftest_parts)

list(APPEND _selftest_defs KICKOS_SELFTEST_REGIONS=${_selftest_regions})
# The one statement of which boards size their images (selftest.h reads it as KICKOS_SELFTEST_FIT).
set(_selftest_fit OFF)
if(NOT KICKOS_HAVE_ASPACE AND DEFINED KICKOS_CHIP_REGION_GRANULE)
  set(_selftest_fit ON)
  list(APPEND _selftest_defs KICKOS_SELFTEST_FIT=1)
else()
  list(APPEND _selftest_defs KICKOS_SELFTEST_FIT=0)
endif()
# main's `ram_bytes`: the blocks of every arm of an image, reserved at start. arena_fit.py leaves out
# the arms it cannot hold, or refuses the build of an emulator's image and says how much it needs.
set(_selftest_ram_bytes "")
set(_selftest_life_ram 1024)
# Two arena granules for authority_cap's peer: the block it owns, and one it reserves with no
# authority. A third is past its budget.
set(_selftest_auth_ram 512)
if(KICKOS_ARCH STREQUAL "sim")
  # A region is a host page.
  set(_selftest_ram_bytes 0x80000)
  set(_selftest_life_ram 8192)
  set(_selftest_auth_ram 8192)
elseif(KICKOS_CHIP STREQUAL "nrf51")
  # Its arena holds little past the default stacks each image's THREADS budgets size: one figure for
  # each image, the bytes its own arms ask.
  set(_selftest_ram_bytes 0 0 272 64 2064 2256 448)
elseif(NOT "${KICKOS_QEMU_MACHINE}" STREQUAL "")
  set(_selftest_ram_bytes 32768)
elseif(KICKOS_CHIP STREQUAL "stm32f411")
  # Every arm's bytes and no more: the image with its console driver leaves the arena little past
  # its default stacks.
  set(_selftest_ram_bytes 14624)
elseif(KICKOS_CHIP STREQUAL "rp2040")
  # A region is 256 bytes at least.
  set(_selftest_ram_bytes 29696)
elseif(KICKOS_CHIP STREQUAL "rp2350")
  set(_selftest_ram_bytes 24576)
elseif(NOT KICKOS_HAVE_ASPACE)
  set(_selftest_ram_bytes 20480)
endif()
if(KICKOS_HAVE_ASPACE)
  set(_selftest_ram_bytes "")
endif()
# Derived from the cut; never a per-board knob.
if(_selftest_parts GREATER 1)
  list(APPEND _selftest_defs KICKOS_TAP_TERSE=1)
endif()

set(_selftest_srcs main.cc selftest_common.cc selftest_word.cc selftest_window.cc
                   "${PROJECT_SOURCE_DIR}/tests/tap/tap.cc")
# Four blocks of arms sit in files of their own. Each still carries the `#if` its block had in
# main.cc, so a file compiled where its guard is off is empty and costs only the header; the
# conditions here spare that parse and must therefore MATCH those guards. Getting one wrong
# cannot shrink a suite: the registration list names every arm, so a file this list omits while
# main.cc still registers its arms is an undefined reference at link.
if(KICKOS_HAVE_ASPACE)
  list(APPEND _selftest_srcs selftest_aspace.cc)
endif()
if(KICKOS_HAVE_ASPACE AND KICKOS_FAULT_ISOLATION AND KICKOS_ARCH STREQUAL "x86_64")
  list(APPEND _selftest_srcs selftest_vector.cc)
endif()
if(KICKOS_AMP_NODE)
  list(APPEND _selftest_srcs selftest_amp.cc)
endif()
if(KICKOS_KERNEL_CORES GREATER 1)
  list(APPEND _selftest_srcs selftest_smp.cc)
endif()

# No arm throws or reads a type at run time. A source property, so it follows the leaf's own
# options and holds on a leaf that compiles with exceptions and RTTI.
set_source_files_properties(${_selftest_srcs} PROPERTIES
  COMPILE_OPTIONS "$<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions;-fno-rtti>")

# An arm whose body left main.cc has EXTERNAL linkage, so the compiler no longer reports it
# unused when its TAP_ADD line goes. Every such arm is declared in selftest.h and registered in
# main.cc, and this holds the two sets equal, which is the guard -Werror=unused-function gives
# the arms that stayed. It reads the files rather than a list, so neither side can be satisfied
# by a name written here.
#
# A commented-out TAP_ADD reads as a registration to a scan that has no notion of comments, and
# the two comment forms need different answers. A /* */ block can span lines, so it is stripped
# from the whole file. A // line comment cannot be stripped safely, a // inside a string literal
# being indistinguishable here, so the match is anchored after a newline and leading blank
# instead: a registration commented out with // has the // between the two and does not match.
# Drop that anchor and the scan reports a //-commented arm as registered, which is the state
# this check exists to prevent.
#
# The match runs on the text rather than on a CMake list of "lines": this file has macro bodies
# that continue a line with a trailing backslash, and turning a newline into a list-separating
# ";" makes that backslash read as an ESCAPED semicolon, silently merging the continued lines
# into one element and losing every match inside them.
file(READ main.cc _selftest_main_raw)
string(REGEX REPLACE "/\\*([^*]|\\*+[^*/])*\\*+/" "" _selftest_main_nocomment "${_selftest_main_raw}")
string(REGEX MATCHALL "\n[ \t]*TAP_ADD(_IRQ|_PINNED)?\\(\"[^\"]*\", *[A-Za-z_][A-Za-z0-9_]*[,)]" _selftest_added "${_selftest_main_nocomment}")
set(_selftest_registered "")
foreach(_row IN LISTS _selftest_added)
  if(_row MATCHES "TAP_ADD(_IRQ|_PINNED)?\\(\"[^\"]*\", *([A-Za-z_][A-Za-z0-9_]*)[,)]")
    list(APPEND _selftest_registered "${CMAKE_MATCH_2}")
  endif()
endforeach()

# A declaration can split `void` from its name across a newline, which a per-line scan cannot
# see: fold newlines to spaces before matching, across the whole header. A declaration's own
# trailing ";" can then double up with MATCHALL's list separator and leave an empty element
# behind, which is dropped rather than fed to the name extraction below.
file(READ selftest.h _selftest_h_raw)
string(REGEX REPLACE "\n" " " _selftest_h_flat "${_selftest_h_raw}")
string(REGEX MATCHALL "void[ \t]+t_[A-Za-z0-9_]*\\([ \t]*\\)[ \t]*;" _selftest_declared_rows "${_selftest_h_flat}")
list(REMOVE_ITEM _selftest_declared_rows "")
foreach(_row IN LISTS _selftest_declared_rows)
  string(REGEX MATCH "(t_[A-Za-z0-9_]*)\\(" _m "${_row}")
  if(NOT "${CMAKE_MATCH_1}" IN_LIST _selftest_registered)
    message(FATAL_ERROR
      "selftest.h declares the arm ${CMAKE_MATCH_1}, which no TAP_ADD line in main.cc "
      "registers. Its body is in a file of its own, so it has external linkage and the "
      "compiler cannot report it unused: the arm would be built into every image and run in "
      "none. Register it, or delete the declaration and the body together.")
  endif()
endforeach()
list(LENGTH _selftest_declared_rows _selftest_declared_n)

# Each region's arm NAMES, read off the same `#if KICKOS_SELFTEST_REGION(<n>)` ... `#undef TAP_ADD`
# bounds that make the split, so an image's permission sets can be cut to the arms it carries.
# Lexical: a name under a nested #if counts whether or not this posture compiles it.
set(_selftest_all_arm_names "")
foreach(_region RANGE 1 ${_selftest_regions})
  string(FIND "${_selftest_main_nocomment}" "#if KICKOS_SELFTEST_REGION(${_region})" _at)
  if(_at EQUAL -1)
    message(FATAL_ERROR "selftest: main.cc has no `#if KICKOS_SELFTEST_REGION(${_region})`")
  endif()
  string(SUBSTRING "${_selftest_main_nocomment}" ${_at} -1 _tail)
  string(FIND "${_tail}" "#undef TAP_ADD" _end)
  if(_end EQUAL -1)
    message(FATAL_ERROR "selftest: main.cc's region ${_region} has no closing `#undef TAP_ADD`")
  endif()
  string(SUBSTRING "${_tail}" 0 ${_end} _body)
  string(REGEX MATCHALL "\n[ \t]*TAP_ADD(_IRQ|_PINNED)?\\(\"[^\"]*\"" _rows "${_body}")
  set(_selftest_arm_names_r${_region} "")
  foreach(_row IN LISTS _rows)
    string(REGEX REPLACE ".*\"([^\"]*)\"$" "\\1" _name "${_row}")
    list(APPEND _selftest_arm_names_r${_region} "${_name}")
  endforeach()
  if(NOT _selftest_arm_names_r${_region})
    message(FATAL_ERROR "selftest: no TAP_ADD line read out of main.cc's region ${_region}")
  endif()
  list(APPEND _selftest_all_arm_names ${_selftest_arm_names_r${_region}})
endforeach()
set_property(GLOBAL PROPERTY KICKOS_SELFTEST_ALL_ARM_NAMES "${_selftest_all_arm_names}")
message(STATUS "selftest: ${_selftest_declared_n} arm(s) declared in selftest.h, all registered")

# tap.cc plans from its runtime registry, so a dropped arm shrinks plan and cases together; only
# this count sees it.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(_selftest_count "${PROJECT_SOURCE_DIR}/tests/static/selftest_demands.py"
    "${CMAKE_CURRENT_SOURCE_DIR}")
# Undefined unless a definition below names it: no header defines it. The per-image
# KICKOS_SELFTEST_CONSOLE_DRIVER is given to no count, so a guard reading it is refused.
list(APPEND _selftest_count --undefined KICKOS_SELFTEST_SPARE_DEV
     --undefined KICKOS_SELFTEST_DEV_BASE --config KICKOS_SELFTEST_PEER=0)
if(KICKOS_ARCH STREQUAL "x86_64")
  list(APPEND _selftest_count --config __x86_64__)
else()
  list(APPEND _selftest_count --undefined __x86_64__)
endif()
if(KICKOS_ARCH STREQUAL "lx6")
  list(APPEND _selftest_count --config __XTENSA__)
else()
  list(APPEND _selftest_count --undefined __XTENSA__)
endif()
if(KICKOS_ARCH STREQUAL "armv8a")
  list(APPEND _selftest_count --config __aarch64__)
else()
  list(APPEND _selftest_count --undefined __aarch64__)
endif()
if(KICKOS_ARCH MATCHES "^armv[67]m$")
  list(APPEND _selftest_count --config __arm__)
else()
  list(APPEND _selftest_count --undefined __arm__)
endif()
if(KICKOS_ARCH_FAMILY STREQUAL "riscv")
  list(APPEND _selftest_count --config __riscv)
else()
  list(APPEND _selftest_count --undefined __riscv)
endif()
if(KICKOS_ARCH STREQUAL "armv6m")
  list(APPEND _selftest_count --config __ARM_ARCH_6M__)
else()
  list(APPEND _selftest_count --undefined __ARM_ARCH_6M__)
endif()
if(KICKOS_ARCH STREQUAL "rxv3")
  list(APPEND _selftest_count --config __RXv3__)
else()
  list(APPEND _selftest_count --undefined __RXv3__)
endif()
if(KICKOS_ARCH STREQUAL "armv7m")
  list(APPEND _selftest_count --config __thumb2__)
else()
  list(APPEND _selftest_count --undefined __thumb2__)
endif()
get_directory_property(_selftest_dir_defs COMPILE_DEFINITIONS)
foreach(_def IN LISTS _selftest_dir_defs _selftest_defs)
  if(_def MATCHES "^[A-Za-z_][A-Za-z0-9_]*(=(0[xX][0-9a-fA-F]+|[1-9][0-9]*|0))?$")
    list(APPEND _selftest_count --config "${_def}")
  endif()
endforeach()
file(GLOB _selftest_count_srcs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cc"
     "${CMAKE_CURRENT_SOURCE_DIR}/*.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_selftest_count_srcs}
             "${PROJECT_SOURCE_DIR}/tests/static/selftest_demands.py")
execute_process(
  COMMAND "${Python3_EXECUTABLE}" ${_selftest_count} --count
  OUTPUT_VARIABLE _selftest_arms
  ERROR_VARIABLE _selftest_arms_err
  RESULT_VARIABLE _selftest_arms_rc)
if(NOT _selftest_arms_rc EQUAL 0)
  message(FATAL_ERROR "selftest: the arms main.cc registers could not be counted: ${_selftest_arms_err}")
endif()
string(STRIP "${_selftest_arms}" _selftest_arms)
string(REPLACE "\n" ";" _selftest_arms "${_selftest_arms}")
list(LENGTH _selftest_arms _selftest_counted)
if(NOT _selftest_counted EQUAL _selftest_regions)
  message(FATAL_ERROR
    "selftest: main.cc registers arms in ${_selftest_counted} region(s), not ${_selftest_regions}")
endif()
set(_selftest_arms_total 0)
foreach(_region_arms IN LISTS _selftest_arms)
  math(EXPR _selftest_arms_total "${_selftest_arms_total} + ${_region_arms}")
endforeach()

# Each arm's workers, as it asks for them: a region board's image seats its widest ask's default
# stacks at start (st_ram_seat), and its link places its arena blocks past them. An ask wider than
# the thread pool is refused, so it seats no more than the pool's workers.
execute_process(
  COMMAND "${Python3_EXECUTABLE}" ${_selftest_count}
  OUTPUT_VARIABLE _selftest_demands
  ERROR_VARIABLE _selftest_demands_err
  RESULT_VARIABLE _selftest_demands_rc)
if(NOT _selftest_demands_rc EQUAL 0)
  message(FATAL_ERROR "selftest: the arms' asks could not be read: ${_selftest_demands_err}")
endif()
string(REGEX MATCHALL "[a-z0-9_]+ workers=[0-9]+" _selftest_workers_rows "${_selftest_demands}")

# <source>, with the first <count> of peer0 to peer3 declared after its tasks, in <dir>, into <out>:
# main's THREADS budget <main_threads>, peer<i>'s the i-th of the list <peer_threads>. On a board that
# does not translate main's `ram_bytes` is _img_ram_bytes, which holds every block its arms
# reserve, and peer0's _img_life_ram, which ram_comes_back fills and authority_cap uses. <served> is 1
# where the instance of stserve is declared beside them. The arms start the peers, never the init:
# each runs the role its argv names. peer3 is on core 0, and on core 2 too where there is one: a
# task narrower than the machine.
# An absolute <source> is one this file rendered into its binary directory.
# A <source> other than <case> takes main's one-line `budgets` and `caps` from <case>.
function(_selftest_part_composition source case count served main_threads peer_threads dir out)
  get_filename_component(_src "${source}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_src}")
  file(READ "${_src}" _text)
  if(NOT source STREQUAL case)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 "${CMAKE_CURRENT_SOURCE_DIR}/${case}")
    _selftest_main_block("${CMAKE_CURRENT_SOURCE_DIR}/${case}" _case_main)
    set(_lines "")
    foreach(_key budgets caps)
      if(NOT _case_main MATCHES "\n    ${_key}: [^\n]*")
        message(FATAL_ERROR "selftest: ${case} states no one-line `${_key}` for main")
      endif()
      string(APPEND _lines "${CMAKE_MATCH_0}")
    endforeach()
    set(_program "\n    program: main")
    string(FIND "${_text}" "${_program}\n" _at)
    if(_at EQUAL -1)
      message(FATAL_ERROR "selftest: ${source} declares no task running program main")
    endif()
    string(LENGTH "${_program}" _len)
    math(EXPR _at "${_at} + ${_len}")
    string(SUBSTRING "${_text}" 0 ${_at} _head)
    string(SUBSTRING "${_text}" ${_at} -1 _tail)
    set(_text "${_head}${_lines}${_tail}")
  endif()
  set(_main_ram "")
  if(NOT "${_img_ram_bytes}" STREQUAL "")
    set(_main_ram " ram_bytes: ${_img_ram_bytes},")
  endif()
  set(_i 0)
  while(_i LESS count)
    list(GET peer_threads ${_i} _threads)
    set(_core "")
    set(_peer_ram "")
    if(_i EQUAL 0 AND _img_life_ram AND NOT KICKOS_HAVE_ASPACE)
      set(_peer_ram ", ram_bytes: ${_img_life_ram}")
    endif()
    if(_i EQUAL 3)
      # PL_DECLARED of selftest_smp.cc, never core 1.
      set(_core "    cores: [0]\n")
      if(KICKOS_KERNEL_CORES GREATER 2)
        set(_core "    cores: [0, 2]\n")
      endif()
    endif()
    string(APPEND _text "\n  - name: peer${_i}\n    program: stpeer\n    priority: 10\n"
"    ceiling: 12\n${_core}    start: on_request\n    authority: [memory, tasks, irq]\n"
"    budgets: { threads: ${_threads}${_peer_ram} }\n")
    math(EXPR _i "${_i} + 1")
  endwhile()
  if(served)
    string(APPEND _text "\n  # Started by task_watch_reports, which passes it the endpoint it serves.\n"
"  - name: peers\n    program: stserve\n    priority: 10\n    ceiling: 12\n    serves: /svc/peers\n"
"    start: on_request\n    authority: [memory, tasks, irq]\n    budgets: { threads: 1 }\n")
  endif()
  string(REPLACE "budgets: { ram_blocks: 48,"
                 "budgets: { threads: ${main_threads},${_main_ram} ram_blocks: 48,"
                 _text "${_text}")
  set(_base "${CMAKE_CURRENT_SOURCE_DIR}")
  if(IS_ABSOLUTE "${source}")
    set(_base "${CMAKE_CURRENT_BINARY_DIR}")
  endif()
  file(RELATIVE_PATH _rel "${_base}" "${_src}")
  set(_dst "${dir}/${_rel}")
  file(CONFIGURE OUTPUT "${_dst}" CONTENT "${_text}" @ONLY)
  set(${out} "${_dst}" PARENT_SCOPE)
endfunction()

# The declaration of task main in <composition>, up to the blank line that ends it.
function(_selftest_main_block composition out)
  file(READ "${composition}" _text)
  string(FIND "${_text}" "\n  - name: main\n" _at)
  if(_at EQUAL -1)
    message(FATAL_ERROR "selftest: ${composition} declares no task main")
  endif()
  string(SUBSTRING "${_text}" ${_at} -1 _main)
  string(FIND "${_main}" "\n\n" _end)
  if(NOT _end EQUAL -1)
    string(SUBSTRING "${_main}" 0 ${_end} _main)
  endif()
  set(${out} "${_main}" PARENT_SCOPE)
endfunction()

# <composition>'s figures of main's ENDPOINTS, NOTIFICATIONS and IRQ_BINDINGS budgets and the slots
# of its capability table, in that order, read off main's one-line `budgets` and `caps`.
function(_selftest_main_budgets composition out)
  _selftest_main_block("${composition}" _main)
  set(_figures "")
  if(NOT _main MATCHES "\n    budgets: {([^}\n]*)}")
    message(FATAL_ERROR "selftest: ${composition} states no one-line `budgets` for main")
  endif()
  set(_stated "${CMAKE_MATCH_1}")
  foreach(_kind endpoints notifications irq_bindings)
    if(NOT _stated MATCHES "[{ ,]${_kind}: *([0-9]+)")
      message(FATAL_ERROR "selftest: ${composition} states no ${_kind} in main's `budgets`, "
        "which the selftest gate expects the arms' skips from")
    endif()
    list(APPEND _figures ${CMAKE_MATCH_1})
  endforeach()
  if(NOT _main MATCHES "\n    caps: ([0-9]+)")
    message(FATAL_ERROR "selftest: ${composition} states no `caps` for main, which the selftest "
      "gate expects the arms' skips from")
  endif()
  list(APPEND _figures ${CMAKE_MATCH_1})
  set(${out} "${_figures}" PARENT_SCOPE)
endfunction()

# The instances of stpeer <composition> declares, and those of stserve.
function(_selftest_peers composition out)
  file(STRINGS "${composition}" _rows REGEX "^[ \t]*program:[ \t]*stpeer[ \t]*$")
  list(LENGTH _rows _n)
  set(${out} ${_n} PARENT_SCOPE)
endfunction()
function(_selftest_servers composition out)
  file(STRINGS "${composition}" _rows REGEX "^[ \t]*program:[ \t]*stserve[ \t]*$")
  list(LENGTH _rows _n)
  set(${out} ${_n} PARENT_SCOPE)
endfunction()

# The program the arms start as peer0 to peer3: the suite's own sources, whose main runs the
# role its argv[1] names (main.cc) and carries no arm.
set(_peer_left_out "${CMAKE_CURRENT_BINARY_DIR}/stpeer_left_out.cc")
file(CONFIGURE OUTPUT "${_peer_left_out}" CONTENT
"// GENERATED by user/apps/common/selftest/CMakeLists.txt for stpeer.
namespace selftest
{
    extern __attribute__((visibility(\"hidden\"))) unsigned char const st_left_out[1] = {};
    extern __attribute__((visibility(\"hidden\"))) int const st_seat_workers = 0;
}
")
# stserve is stpeer under a name of its own, so that a create of stpeer never takes the one
# instance declared to serve an endpoint.
foreach(_peer_program stpeer stserve)
  add_executable(${_peer_program} ${_selftest_srcs} "${_peer_left_out}")
  target_link_libraries(${_peer_program} PRIVATE kickos)
  target_include_directories(${_peer_program} PRIVATE "${PROJECT_SOURCE_DIR}/tests/tap"
                             "${PROJECT_SOURCE_DIR}/user/apps/common/include"
                             "${PROJECT_BINARY_DIR}/generated/chip")
  target_compile_definitions(${_peer_program} PRIVATE ${_selftest_defs} KICKOS_SELFTEST_PEER=1
    KICKOS_SELFTEST_PEERS=0 KICKOS_SELFTEST_SERVERS=0 KICKOS_SELFTEST_IRQ_BINDINGS=0
    KICKOS_SELFTEST_FIRST_REGION=1
    KICKOS_SELFTEST_LAST_REGION=${_selftest_regions} KICKOS_TAP_MAX_TESTS=1
    KICKOS_SELFTEST_SEAT_WORKERS=0)
  # The arms compile into the peer and run in none of its roles.
  target_compile_options(${_peer_program} PRIVATE -Wno-unused-function)
  if(NOT KICKOS_ARCH STREQUAL "sim")
    target_compile_options(${_peer_program} PRIVATE -Os)
  endif()
endforeach()

# On a region board each image is linked twice: once with every arm, for its size, and once with
# the arms that link's arena cannot back left out (arena_fit.py). The sources compile once.
set(_img_index 0)
set(_img_ram_tag "")
foreach(_img IN LISTS _selftest_images)
  list(GET _selftest_region_lo ${_img_index} _img_lo)
  list(GET _selftest_region_hi ${_img_index} _img_hi)
  list(GET _selftest_image_console ${_img_index} _img_console)
  math(EXPR _img_index "${_img_index} + 1")
  set(_img_left_out "${CMAKE_CURRENT_BINARY_DIR}/${_img}_left_out.cc")
  if(_selftest_fit)
    set(_img_compile ${_img}_core)
    add_library(${_img_compile} OBJECT ${_selftest_srcs})
    add_executable(${_img} $<TARGET_OBJECTS:${_img_compile}> "${_img_left_out}")
  else()
    set(_img_compile ${_img})
    add_executable(${_img} ${_selftest_srcs} "${_img_left_out}")
  endif()
  # An image declares only the peers its own arms hold at once, so its RAM pays for no other
  # part's.
  set(_img_served 0)
  set(_img_ram_bytes "${_selftest_ram_bytes}")
  list(LENGTH _selftest_ram_bytes _figures)
  if(_figures GREATER 1)
    math(EXPR _at "${_img_index} - 1")
    list(GET _selftest_ram_bytes ${_at} _img_ram_bytes)
    set(_img_ram_tag "_r${_img_ram_bytes}")
  endif()
  set(_img_life_ram "")
  foreach(_region RANGE ${_img_lo} ${_img_hi})
    if("task_watch_reports" IN_LIST _selftest_arm_names_r${_region})
      set(_img_served 1)
    endif()
    if("ram_comes_back" IN_LIST _selftest_arm_names_r${_region})
      set(_img_life_ram ${_selftest_life_ram})
    elseif("authority_cap" IN_LIST _selftest_arm_names_r${_region} AND NOT _img_life_ram)
      set(_img_life_ram ${_selftest_auth_ram})
    endif()
  endforeach()
  # The peers its arms hold at once, the workers main spawns and those each peer spawns beside its
  # entry, each the most one of its arms asks. An arm's i-th task at once lands on peer<i>.
  set(_img_need 0)
  set(_img_workers 0)
  set(_img_peer_workers 0)
  set(_img_peer_threads 1 1 1 1)
  foreach(_region RANGE ${_img_lo} ${_img_hi})
    foreach(_arm IN LISTS _selftest_arm_names_r${_region})
      string(REGEX MATCH "(^|\n)${_arm} workers=([0-9]+) tasks=([0-9]+) [^\n]* peer_workers=([0-9]+)"
             _m "${_selftest_demands}")
      if(NOT _m)
        continue()
      endif()
      set(_arm_workers ${CMAKE_MATCH_2})
      set(_arm_tasks ${CMAKE_MATCH_3})
      set(_arm_peer_workers ${CMAKE_MATCH_4})
      if(_arm_workers GREATER _img_workers)
        set(_img_workers ${_arm_workers})
      endif()
      if(_arm_peer_workers GREATER _img_peer_workers)
        set(_img_peer_workers ${_arm_peer_workers})
      endif()
      math(EXPR _arm_peer_threads "${_arm_peer_workers} + 1")
      set(_at 0)
      while(_at LESS _arm_tasks AND _at LESS 4)
        list(GET _img_peer_threads ${_at} _was)
        if(_arm_peer_threads GREATER _was)
          list(REMOVE_AT _img_peer_threads ${_at})
          list(INSERT _img_peer_threads ${_at} ${_arm_peer_threads})
        endif()
        math(EXPR _at "${_at} + 1")
      endwhile()
      if(NOT _arm STREQUAL "task_watch_reports" AND _arm_tasks GREATER _img_need)
        set(_img_need ${_arm_tasks})
      endif()
    endforeach()
  endforeach()
  math(EXPR _img_main_threads "${_img_workers} + 1")
  string(REPLACE ";" "" _img_peer_tag "${_img_peer_threads}")
  set(_img_sys "_peers${_img_need}_t${_img_main_threads}_${_img_peer_tag}")
  set(_img_dir "${CMAKE_CURRENT_BINARY_DIR}/${_img_sys}")
  if(_img_served)
    string(APPEND _img_dir "s")
    string(APPEND _img_sys "_served")
  endif()
  if(_img_life_ram)
    string(APPEND _img_dir "r")
    string(APPEND _img_sys "_life")
  endif()
  string(APPEND _img_dir "${_img_ram_tag}")
  string(APPEND _img_sys "${_img_ram_tag}")
  if(_img_console STREQUAL "kernel" AND _selftest_partition)
    set(_img_nodes "")
    set(_img_node_at 0)
    foreach(_node IN LISTS _selftest_partition)
      # Every other node's is an echo peer's, which starts no peer.
      set(_img_node_need 0)
      set(_img_node_served 0)
      if(_img_node_at EQUAL KICKOS_AMP_NODE_ID)
        set(_img_node_need ${_img_need})
        set(_img_node_served ${_img_served})
      endif()
      _selftest_part_composition("${_node}" "${_node}" ${_img_node_need} ${_img_node_served}
                                 ${_img_main_threads} "${_img_peer_threads}" "${_img_dir}" _node)
      list(APPEND _img_nodes "${_node}")
      math(EXPR _img_node_at "${_img_node_at} + 1")
    endforeach()
    kickos_app_system(${_img} PARTITION ${_img_nodes} SYSTEM selftest${_img_sys}_system)
  elseif(_img_console STREQUAL "kernel" AND KICKOS_AMP_NODE)
    _selftest_part_composition(${_selftest_amp_dir}/node0.yaml ${_selftest_amp_dir}/node0.yaml
                               ${_img_need} ${_img_served} ${_img_main_threads}
                               "${_img_peer_threads}" "${_img_dir}" _c)
    kickos_app_system(${_img} COMPOSITION "${_c}" SYSTEM selftest${_img_sys}_system)
  elseif(_img_console STREQUAL "kernel")
    _selftest_part_composition(${_selftest_case} ${_selftest_case} ${_img_need} ${_img_served}
                               ${_img_main_threads} "${_img_peer_threads}" "${_img_dir}" _c)
    kickos_app_system(${_img} COMPOSITION "${_c}" SYSTEM selftest${_img_sys}_system)
  else()
    _selftest_part_composition("${CMAKE_CURRENT_BINARY_DIR}/consoles/${_img_console}.yaml"
                               ${_selftest_case} ${_img_need} ${_img_served} ${_img_main_threads}
                               "${_img_peer_threads}" "${_img_dir}" _c)
    kickos_app_system(${_img} COMPOSITION "${_c}" SYSTEM selftest_${_img_console}${_img_sys}_system)
    target_compile_definitions(${_img_compile} PRIVATE KICKOS_SELFTEST_CONSOLE_DRIVER=1)
  endif()
  kickos_emit_image(${_img})
  get_target_property(_img_system ${_img} KICKOS_APP_SYSTEM)
  get_property(_img_composition GLOBAL PROPERTY KICKOS_APP_SYSTEM_${_img_system})
  list(GET _img_composition 0 _img_first)
  if(_img_first STREQUAL "PARTITION")
    math(EXPR _img_at "${KICKOS_AMP_NODE_ID} + 1")
    list(GET _img_composition ${_img_at} _img_composition)
  endif()
  _selftest_peers("${_img_composition}" _img_peers)
  _selftest_servers("${_img_composition}" _img_servers)
  math(EXPR _img_tasks "${_img_peers} + ${_img_servers}")
  set_target_properties(${_img} PROPERTIES KICKOS_SELFTEST_PEERS ${_img_tasks}
                        KICKOS_SELFTEST_WORKERS ${_img_workers}
                        KICKOS_SELFTEST_PEER_WORKERS ${_img_peer_workers}
                        KICKOS_SELFTEST_RAM_BYTES "${_img_ram_bytes}")
  _selftest_main_budgets("${_img_composition}" _img_budgets)
  list(GET _img_budgets 0 _img_endpoints)
  list(GET _img_budgets 1 _img_notifications)
  list(GET _img_budgets 2 _img_irq_bindings)
  list(GET _img_budgets 3 _img_caps)
  if(_img_endpoints LESS _selftest_endpoint_peak)
    message(FATAL_ERROR
      "selftest: main holds up to ${_selftest_main_endpoints} endpoint(s) and task_exit_member_exit "
      "creates 2 more, past the endpoints budget ${_img_endpoints} ${_img_composition} states")
  endif()
  set_target_properties(${_img} PROPERTIES KICKOS_SELFTEST_ENDPOINTS ${_img_endpoints}
                        KICKOS_SELFTEST_NOTIFICATIONS ${_img_notifications}
                        KICKOS_SELFTEST_IRQ_BINDINGS ${_img_irq_bindings}
                        KICKOS_SELFTEST_CAPS ${_img_caps})
  if(_selftest_fit)
    target_link_libraries(${_img_compile} PRIVATE KickOS::kickos ${_img_system})
    set_target_properties(${_img} PROPERTIES KICKOS_SELFTEST_CORE ${_img_compile})
  endif()
  target_include_directories(${_img_compile} PRIVATE "${PROJECT_SOURCE_DIR}/tests/tap"
                             "${PROJECT_SOURCE_DIR}/user/apps/common/include"
                             "${PROJECT_BINARY_DIR}/generated/chip")
  target_compile_definitions(${_img_compile} PRIVATE ${_selftest_defs}
    KICKOS_SELFTEST_FIRST_REGION=${_img_lo} KICKOS_SELFTEST_LAST_REGION=${_img_hi}
    KICKOS_SELFTEST_PEER=0 KICKOS_SELFTEST_PEERS=${_img_peers}
    KICKOS_SELFTEST_SERVERS=${_img_servers} KICKOS_SELFTEST_IRQ_BINDINGS=${_img_irq_bindings})
  # Recorded on the target, so a gate picks an image's skip and partial sets by the regions
  # it carries and its console, instead of by a name written out a second time.
  set_target_properties(${_img} PROPERTIES
    KICKOS_SELFTEST_FIRST_REGION "${_img_lo}" KICKOS_SELFTEST_LAST_REGION "${_img_hi}"
    KICKOS_SELFTEST_CONSOLE "${_img_console}"
    KICKOS_IMAGE_JUDGE tests/integration/check_tap_stream.sh)
  # At the fleet Debug default this app's .text overflows the 64K-flash parts.
  if(NOT KICKOS_ARCH STREQUAL "sim")
    target_compile_options(${_img_compile} PRIVATE -Os)
  endif()
endforeach()
set_property(GLOBAL PROPERTY KICKOS_SELFTEST_IMAGES "${_selftest_images}")
set_property(GLOBAL PROPERTY KICKOS_SELFTEST_PARTS ${_selftest_parts})

# The linked image, for the host gates that read it beside its map.
foreach(_img IN LISTS _selftest_images)
  set_target_properties(${_img} PROPERTIES KICKOS_IMAGE_ELF "$<TARGET_FILE:${_img}>")
endforeach()
kickos_shape_runs(_selftest_variants)
if(KICKOS_ARCH STREQUAL "x86_64" AND _selftest_variants)
  # OVMF places an image at its preferred base when it can, so every other image boots with
  # firmware's relocation pass idle. 1 TiB is past any q35 RAM this tree boots, so firmware
  # has to move this one, and with it the kernel's view of the program it embeds.
  # Its own image header comes with KickOS::kernel, so selftest's is left out.
  add_executable(selftest_rebased
    "$<FILTER:$<TARGET_OBJECTS:selftest>,EXCLUDE,image_header[.]c[.]o>")
  set_target_properties(selftest_rebased PROPERTIES LINKER_LANGUAGE CXX
    ADDITIONAL_CLEAN_FILES "$<TARGET_FILE:selftest_rebased>.map")
  target_link_libraries(selftest_rebased PRIVATE $<TARGET_PROPERTY:selftest,LINK_LIBRARIES>)
  target_link_options(selftest_rebased PRIVATE $<TARGET_PROPERTY:selftest,LINK_OPTIONS>
                                               "LINKER:--image-base=0x10000000000")
  kickos_image_link(selftest_rebased)
  set_target_properties(selftest PROPERTIES
    KICKOS_REBASED_IMAGE_FILE "$<TARGET_FILE:selftest_rebased>")
  # The same image whose kernel moves to five-level paging before it adopts the regime, as
  # firmware that enables them leaves it.
  add_executable(selftest_la57
    "$<FILTER:$<TARGET_OBJECTS:selftest>,EXCLUDE,image_header[.]c[.]o>")
  set_target_properties(selftest_la57 PROPERTIES LINKER_LANGUAGE CXX
    ADDITIONAL_CLEAN_FILES "$<TARGET_FILE:selftest_la57>.map"
    KICKOS_IMAGE_KERNEL_OBJECTS "$<TARGET_OBJECTS:kickos_x86_64_la57_witness>")
  target_link_libraries(selftest_la57 PRIVATE $<TARGET_PROPERTY:selftest,LINK_LIBRARIES>)
  target_link_options(selftest_la57 PRIVATE $<TARGET_PROPERTY:selftest,LINK_OPTIONS>)
  add_dependencies(selftest_la57 kickos_x86_64_la57_witness)
  set_property(TARGET selftest_la57 APPEND PROPERTY LINK_DEPENDS
    "$<TARGET_OBJECTS:kickos_x86_64_la57_witness>")
  kickos_image_link(selftest_la57)
  set_target_properties(selftest PROPERTIES
    KICKOS_LA57_IMAGE_FILE "$<TARGET_FILE:selftest_la57>")
endif()


# tap.cc sizes its registry from KICKOS_TAP_MAX_TESTS. Per IMAGE and not per board, so it
# cannot go through _selftest_defs, which applies one list to every image. An arm the count
# misses overflows the registry and run_all() reports tap_registry_overflow.
#
# The SAME number is what a gate outside the image expects the run to plan, so each image
# records its own on itself and the gate reads it off the image it boots: a gate that picked
# the images by hand would be a second statement of which region is in which.
set(_img_index 0)
set(_selftest_plan "")
foreach(_img IN LISTS _selftest_images)
  list(GET _selftest_region_lo ${_img_index} _img_lo)
  list(GET _selftest_region_hi ${_img_index} _img_hi)
  math(EXPR _img_index "${_img_index} + 1")
  set(_img_arms 0)
  foreach(_region RANGE ${_img_lo} ${_img_hi})
    math(EXPR _at "${_region} - 1")
    list(GET _selftest_arms ${_at} _region_arms)
    math(EXPR _img_arms "${_img_arms} + ${_region_arms}")
  endforeach()
  if(_img_arms EQUAL 0)
    message(FATAL_ERROR
      "selftest: ${_img} registers no arm in this posture over region(s) ${_img_lo}-${_img_hi}, "
      "so it would plan zero arms and pass.")
  endif()
  set(_img_names "")
  foreach(_region RANGE ${_img_lo} ${_img_hi})
    list(APPEND _img_names ${_selftest_arm_names_r${_region}})
  endforeach()
  set(_img_compile ${_img})
  set(_img_left_out "${CMAKE_CURRENT_BINARY_DIR}/${_img}_left_out.cc")
  set(_img_seat_line "")
  if(_selftest_fit)
    set(_img_seat 0)
    foreach(_row IN LISTS _selftest_workers_rows)
      string(REGEX REPLACE " workers=.*" "" _arm "${_row}")
      string(REGEX REPLACE ".* workers=" "" _workers "${_row}")
      if(_arm IN_LIST _img_names AND _workers GREATER _img_seat)
        set(_img_seat ${_workers})
      endif()
    endforeach()
    get_target_property(_img_workers ${_img} KICKOS_SELFTEST_WORKERS)
    if(_img_seat GREATER _img_workers)
      set(_img_seat ${_img_workers})
    endif()
    set(_img_compile ${_img}_core)
    target_compile_definitions(${_img_compile} PRIVATE KICKOS_SELFTEST_SEAT_WORKERS=${_img_seat})
    set(_img_left_out "${CMAKE_CURRENT_BINARY_DIR}/${_img}_sizing_left_out.cc")
    set(_img_seat_line
        "    extern __attribute__((visibility(\"hidden\"))) int const st_seat_workers = 0;\n")
  endif()
  target_compile_definitions(${_img_compile} PRIVATE KICKOS_TAP_MAX_TESTS=${_img_arms})
  # One bit per registration, the same size in the sizing link and the image.
  math(EXPR _img_left_out_bytes "(${_img_arms} + 7) / 8")
  set_target_properties(${_img} PROPERTIES KICKOS_SELFTEST_LEFT_OUT_BYTES ${_img_left_out_bytes})
  # A sizing link, or an image no link sizes, leaves no arm out.
  file(CONFIGURE OUTPUT "${_img_left_out}" CONTENT
"// GENERATED by user/apps/common/selftest/CMakeLists.txt for ${_img}.
namespace selftest
{
    extern __attribute__((visibility(\"hidden\"))) unsigned char const st_left_out[${_img_left_out_bytes}] = {};
${_img_seat_line}}
")
  set_target_properties(${_img} PROPERTIES KICKOS_TAP_ARMS "${_img_arms}"
                                           KICKOS_SELFTEST_ARM_NAMES "${_img_names}")
  list(APPEND _selftest_plan "${_img} plans ${_img_arms} (region(s) ${_img_lo}-${_img_hi})")
endforeach()
# The sizing link of each image on a region board, and what its map leaves out.
if(_selftest_fit)
  kickos_ram_region_rule("${KICKOS_CHIP_REGION_GRANULE}" "${KICKOS_CHIP_REGION_POW2}"
                         _selftest_stack_rule "${KICKOS_USER_STACK_SIZE}")
  list(GET _selftest_stack_rule 0 _selftest_stack_size)
  list(GET _selftest_stack_rule 1 _selftest_stack_align)
  math(EXPR _selftest_stack_stride "(${_selftest_stack_size} + ${_selftest_stack_align} - 1)
       / ${_selftest_stack_align} * ${_selftest_stack_align}")
  # An emulator board runs every arm the posture carries: an image leaving one out does not build.
  set(_selftest_fit_refuses list)
  if(NOT "${KICKOS_QEMU_MACHINE}" STREQUAL "")
    set(_selftest_fit_refuses refuse)
  endif()
  set(_selftest_workers_file "${CMAKE_CURRENT_BINARY_DIR}/selftest_workers.txt")
  string(REPLACE ";" "\n" _selftest_workers_text "${_selftest_workers_rows}")
  string(REPLACE " workers=" " " _selftest_workers_text "${_selftest_workers_text}")
  file(CONFIGURE OUTPUT "${_selftest_workers_file}" CONTENT "${_selftest_workers_text}\n")
  foreach(_img IN LISTS _selftest_images)
    get_target_property(_img_system ${_img} KICKOS_APP_SYSTEM)
    set(_sizing ${_img}_sizing)
    add_executable(${_sizing} $<TARGET_OBJECTS:${_img}_core>
                   "${CMAKE_CURRENT_BINARY_DIR}/${_img}_sizing_left_out.cc")
    get_target_property(_img_left_out_bytes ${_img} KICKOS_SELFTEST_LEFT_OUT_BYTES)
    get_target_property(_img_workers ${_img} KICKOS_SELFTEST_WORKERS)
    get_target_property(_img_ram_bytes ${_img} KICKOS_SELFTEST_RAM_BYTES)
    target_link_libraries(${_sizing} PRIVATE KickOS::kickos ${_img_system})
    kickos_image_link(${_sizing})
    target_link_options(${_sizing} PRIVATE
      "LINKER:-T,${CMAKE_CURRENT_SOURCE_DIR}/arena_records.ld")
    set(_out "${CMAKE_CURRENT_BINARY_DIR}/${_img}")
    add_custom_command(
      OUTPUT "${_out}_left_out.cc" "${_out}_left_out.txt" "${_out}_arena_ask.ld"
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/arena_fit.py"
              "$<TARGET_FILE:${_sizing}>" "${CMAKE_NM}" "${CMAKE_OBJCOPY}"
              "${_selftest_workers_file}" ${_img_workers} ${_selftest_stack_align}
              ${_selftest_stack_stride} "prefix=${KICKOS_C_SYMBOL_PREFIX}" ${_img_left_out_bytes}
              ${_selftest_fit_refuses} ${_img_ram_bytes}
              "${_out}_left_out.cc" "${_out}_left_out.txt" "${_out}_arena_ask.ld" ${_img}
      DEPENDS ${_sizing} "${CMAKE_CURRENT_SOURCE_DIR}/arena_fit.py" "${_selftest_workers_file}"
      VERBATIM)
    target_link_options(${_img} PRIVATE
      "LINKER:-T,${CMAKE_CURRENT_SOURCE_DIR}/arena_records.ld" "LINKER:-T,${_out}_arena_ask.ld")
    set_property(TARGET ${_img} APPEND PROPERTY LINK_DEPENDS "${_out}_arena_ask.ld")
    set_target_properties(${_img} PROPERTIES KICKOS_SELFTEST_LEFT_OUT "${_out}_left_out.txt")
  endforeach()
endif()

if(_selftest_parts GREATER 1)
  string(REPLACE ";" ", " _selftest_plan "${_selftest_plan}")
  message(STATUS
    "selftest: split into ${_selftest_parts} images over ${_selftest_regions} regions: "
    "${_selftest_plan} (${_selftest_arms_total} together)")
endif()
