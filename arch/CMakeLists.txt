# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

if(KICKOS_ARCH STREQUAL "sim")
  kickos_host_directory()
endif()

if(KICKOS_CHIP STREQUAL "esp32c6" AND KICKOS_AMP_OWN_IMAGE AND KICKOS_AMP_NODE_ID EQUAL 1)
  add_compile_definitions(KICKOS_RV32_LP=1)
else()
  add_compile_definitions(KICKOS_RV32_LP=0)
endif()
# The ESP32-C6 HP core keeps the user-level trap CSRs, which user code reads and writes. The LP
# core has no user mode, and a core without them traps on the access.
if(KICKOS_CHIP STREQUAL "esp32c6" AND NOT (KICKOS_AMP_OWN_IMAGE AND KICKOS_AMP_NODE_ID EQUAL 1))
  add_compile_definitions(KICKOS_RV32_U_TRAP_CSRS=1)
else()
  add_compile_definitions(KICKOS_RV32_U_TRAP_CSRS=0)
endif()

# --- Seam fallbacks: the lone-TU rule ----------------------------------------
# A seam whose backend is optional gets its fallback in a translation unit of its own,
# <symbol>_default.cc, defining exactly one symbol: a second symbol drags the member in beside
# a backend that defines the seam, and the two collide. The one-definition fallbacks are rows
# of seam_defaults.cmake, generated into the build tree.
#
# How a seam resolves: the link scans kickos_kernel, then kickos_chip_<chip>, then
# kickos_arch_<arch> (_kickos_group in the root CMakeLists.txt). The chip archive is linked whole,
# so a chip's definition always replaces the fallback. A second definition of the same symbol fails
# the link only where its own file is linked too: every chip file is, an arch file only where
# something needs it. Within the arch archive the first member defining the symbol is extracted, so
# the fallbacks are listed last.
# kickos_kernel never holds a fallback for a seam it declares, being scanned first.
include(${CMAKE_CURRENT_SOURCE_DIR}/seam_defaults.cmake)
set(KICKOS_SEAM_DEFAULTS_COMMON
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_console_flush_sync_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_console_reclaim_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_console_retune_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_console_tx_backend_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_console_reclaim_window_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_cpu_clock_set_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_diag_led_init_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_diag_led_set_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_dma_confine_default.cc
  common/arch_irq_line_core_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_irq_line_kernel_owned_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_irq_route_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_fault_is_user_thread_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_fault_redirect_to_exit_default.cc
  common/arch_frame_pool_bounds_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_periph_clock_hz_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_periph_enable_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_periph_disable_default.cc
  common/arch_periph_reg_write_default.cc
  common/arch_pinmux_set_default.cc
  common/kfault_terminate_default.cc)
# An M-profile part resets through the architecture; anything else declines unless its chip
# answers.
if(NOT KICKOS_ARCH_FAMILY STREQUAL "arm")
  list(APPEND KICKOS_SEAM_DEFAULTS_COMMON ${KICKOS_SEAM_DEFAULTS_DIR}/arch_reboot_default.cc)
endif()
if(KICKOS_FAULT_ISOLATION)
  list(REMOVE_ITEM KICKOS_SEAM_DEFAULTS_COMMON
    ${KICKOS_SEAM_DEFAULTS_DIR}/arch_fault_is_user_thread_default.cc
    ${KICKOS_SEAM_DEFAULTS_DIR}/arch_fault_redirect_to_exit_default.cc)
endif()
# Swapped, not added: both TUs define kfault_terminate.
if(KICKOS_CHIP_EXITS_ON_FAULT)
  list(REMOVE_ITEM KICKOS_SEAM_DEFAULTS_COMMON common/kfault_terminate_default.cc)
  list(APPEND KICKOS_SEAM_DEFAULTS_COMMON common/kfault_terminate_shutdown.cc)
endif()

set(KICKOS_SEAM_DEFAULTS_ARM
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_bitband_present_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_idle_wait_default.cc
  ${KICKOS_SEAM_DEFAULTS_DIR}/arch_shutdown_default.cc
  arm/common/arch_reboot_default.cc
  arm/common/kickos_arch_mpu_commit_default.cc)
if(KICKOS_HAVE_MPU)
  list(APPEND KICKOS_SEAM_DEFAULTS_ARM
    arm/common/arch_mpu_encode_default.cc
    arm/common/arch_arm_mpu_pmsav7.cc
    arm/common/kickos_arm_mpu_fixed_default.cc)
endif()

# --- The arch archive --------------------------------------------------------
# arch/<family>/<arch>/sources.cmake is included into this directory scope, so its paths are
# relative here and a source property it sets applies. It sets KICKOS_ARCH_SOURCES and, where
# needed, KICKOS_ARCH_PRIVATE_INCLUDE_DIRS, KICKOS_ARCH_LINK_LIBRARIES and KICKOS_ARCH_HOSTED.
set(_kos_arch_dir "${KICKOS_ARCH_FAMILY}/${KICKOS_ARCH}")
if(KICKOS_ARCH_FAMILY STREQUAL KICKOS_ARCH)
  # The sim's backend sits at arch/sim, with no family level.
  set(_kos_arch_dir "${KICKOS_ARCH}")
endif()
set(_kos_arch_optin "${CMAKE_CURRENT_SOURCE_DIR}/${_kos_arch_dir}/sources.cmake")
if(NOT EXISTS "${_kos_arch_optin}")
  message(FATAL_ERROR "KickOS: arch backend '${KICKOS_ARCH}' not available "
    "(no ${_kos_arch_optin})")
endif()
set(KICKOS_ARCH_SOURCES "")
set(KICKOS_ARCH_PRIVATE_INCLUDE_DIRS "")
set(KICKOS_ARCH_LINK_LIBRARIES "")
set(KICKOS_ARCH_HOSTED OFF)
include("${_kos_arch_optin}")
if(NOT KICKOS_ARCH_SOURCES)
  message(FATAL_ERROR
    "KickOS: ${_kos_arch_optin} sets no KICKOS_ARCH_SOURCES, so the arch archive would be "
    "empty and every seam it answers would resolve to a fallback or to nothing.")
endif()

list(APPEND KICKOS_ARCH_SOURCES common/arch_chip_tables.cc)
# Unset on the sim, whose granule is the host page.
if(DEFINED KICKOS_CHIP_REGION_GRANULE)
  list(APPEND KICKOS_ARCH_SOURCES common/arch_mpu_region_rule.cc)
endif()
set(_kos_arch_fallbacks ${KICKOS_ARCH_SOURCES})
list(FILTER _kos_arch_fallbacks INCLUDE REGEX "_default[.]cc$")
list(FILTER KICKOS_ARCH_SOURCES EXCLUDE REGEX "_default[.]cc$")
add_library(kickos_arch_${KICKOS_ARCH} STATIC ${KICKOS_ARCH_SOURCES} ${_kos_arch_fallbacks})
# Test-only: the stack-limit plant check_splim_plant.sh configures a tree of its own with.
set(KICKOS_SPLIM_PLANT "" CACHE STRING "test-only: msp or kblock, a privileged stack overflow")
option(KICKOS_SPLIM_PLANT_UNLIMITED "test-only: the plant with the live stack's limit lifted" OFF)
if(KICKOS_SPLIM_PLANT)
  if(NOT "${KICKOS_SPLIM_PLANT_SCRATCH}" STREQUAL "check_splim_plant.sh")
    message(FATAL_ERROR "KickOS: KICKOS_SPLIM_PLANT builds a kernel that overflows a privileged "
      "stack on purpose. Only tests/integration/check_splim_plant.sh configures it, in a scratch "
      "tree of its own.")
  endif()
  if(NOT KICKOS_HAVE_STACK_LIMIT OR NOT KICKOS_SPLIM_PLANT MATCHES "^(msp|kblock)$")
    message(FATAL_ERROR "KICKOS_SPLIM_PLANT is msp or kblock, on a chip with stack limit registers")
  endif()
  string(TOUPPER "${KICKOS_SPLIM_PLANT}" _plant)
  target_compile_definitions(kickos_arch_${KICKOS_ARCH} PRIVATE KICKOS_SPLIM_PLANT_${_plant}=1)
  if(KICKOS_SPLIM_PLANT_UNLIMITED)
    target_compile_definitions(kickos_arch_${KICKOS_ARCH} PRIVATE KICKOS_SPLIM_PLANT_UNLIMITED=1)
  endif()
endif()
if(KICKOS_ARCH_HOSTED)
  kickos_apply_hosted(kickos_arch_${KICKOS_ARCH})
else()
  kickos_apply_freestanding(kickos_arch_${KICKOS_ARCH})
endif()
target_include_directories(kickos_arch_${KICKOS_ARCH} PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/${_kos_arch_dir}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
if(KICKOS_ARCH_PRIVATE_INCLUDE_DIRS)
  target_include_directories(kickos_arch_${KICKOS_ARCH} PRIVATE
    ${KICKOS_ARCH_PRIVATE_INCLUDE_DIRS})
endif()
if(KICKOS_ARCH_LINK_LIBRARIES)
  target_link_libraries(kickos_arch_${KICKOS_ARCH} PUBLIC ${KICKOS_ARCH_LINK_LIBRARIES})
endif()
target_include_directories(kickos_arch_${KICKOS_ARCH} PRIVATE "${PROJECT_BINARY_DIR}/generated/chip")
target_include_directories(kickos_arch_${KICKOS_ARCH} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/common")
kickos_export_targets(kickos_arch_${KICKOS_ARCH})
set(KICKOS_ARCH_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/${_kos_arch_dir}/include" PARENT_SCOPE)

# kickos_system sits above the arch layer: include its headers, never link it. user/include
# is for abi.h's selectors, the KOS_SHUTDOWN_* an arch reset reads.
target_include_directories(kickos_arch_${KICKOS_ARCH} PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../system/include" "${CMAKE_CURRENT_SOURCE_DIR}/../user/include")

if(KICKOS_HAVE_ASPACE)
  kickos_privatise_runtime(kickos_arch_${KICKOS_ARCH})
  # arch_context_init takes the address of kickos_user_thread_return, which is app text.
  kickos_split_image_tu(kickos_arch_${KICKOS_ARCH}
    "${KICKOS_ARCH_FAMILY}/${KICKOS_ARCH}/arch_${KICKOS_ARCH}.cc")
endif()

# No privileged TU may reach thread-local storage. Registered on every cross board, not only
# where KICKOS_TLS is on.
if(KICKOS_BUILD_TESTS AND NOT (KICKOS_ARCH STREQUAL "sim"))
  set(_no_tls_scan
      "$<TARGET_FILE:kickos_kernel>"
      "$<TARGET_FILE:kickos_arch_${KICKOS_ARCH}>"
      "$<TARGET_FILE:kickos_chip_${KICKOS_CHIP}>"
      "$<TARGET_FILE:kickos_lib>")
  if(TARGET kickos_string_scan)
    list(APPEND _no_tls_scan "$<TARGET_FILE:kickos_string_scan>")
  endif()
  # One member of libkickos_user.a, never the whole archive: the rest is unprivileged. A
  # thread_local in newlib_reent.cc is read on the wrong thread pointer, since the context
  # switch seats its word. x86_64 builds no newlib_reent.cc, and the gate refuses a scan that
  # names a missing member.
  if(NOT KICKOS_ARCH STREQUAL "x86_64")
    foreach(_p IN LISTS KICKOS_LIBC_PROFILES)
      list(APPEND _no_tls_scan "$<TARGET_FILE:kickos_user_${_p}>::newlib_reent.cc.obj")
    endforeach()
  endif()
  add_test(
    NAME    no_privileged_tls
    COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_no_privileged_tls.sh"
            "${CMAKE_READELF}" "${CMAKE_NM}"
            ${_no_tls_scan})
  set_tests_properties(no_privileged_tls PROPERTIES TIMEOUT 60 LABELS host)
endif()

# el2.cc with one EL0 instruction left trapping to EL2, for the image that witnesses the trap
# path on the machine entered there (user/apps/common/fault). Once per layout HCR_EL2.E2H
# selects: the board's core has no FEAT_VHE and the later core runs with E2H set.
if(KICKOS_BUILD_TESTS AND KICKOS_CHIP STREQUAL "virt_arm64"
   AND KICKOS_CONFIG_VARIANT MATCHES "^(base|a710)$")
  add_library(kickos_arm64_el2_witness OBJECT arm64/common/el2.cc)
  kickos_apply_freestanding(kickos_arm64_el2_witness)
  target_include_directories(kickos_arm64_el2_witness PRIVATE
    $<TARGET_PROPERTY:kickos_arch_${KICKOS_ARCH},INCLUDE_DIRECTORIES>)
  target_compile_options(kickos_arm64_el2_witness PRIVATE
    $<TARGET_PROPERTY:kickos_arch_${KICKOS_ARCH},COMPILE_OPTIONS>)
  target_compile_definitions(kickos_arm64_el2_witness PRIVATE
    $<TARGET_PROPERTY:kickos_arch_${KICKOS_ARCH},COMPILE_DEFINITIONS>
    KICKOS_ARM64_EL2_TRAP_WITNESS)
endif()

# No archive holding kernel text may emit a GOT reference, name the app's runtime or name a C++
# allocation operator: a weak extern in a TU left off kickos_split_image_tu emits the first and
# the link stays clean until something forces .got to be placed, and the kernel's own runtime goes
# by the kickos/kruntime.h names. kickos_lib is left out: on these boards it is user code.
if(KICKOS_BUILD_TESTS AND KICKOS_HAVE_ASPACE)
  add_test(
    NAME    kernel_got
    COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_kernel_got.sh"
            "${CMAKE_READELF}" "${CMAKE_NM}"
            "$<TARGET_FILE:kickos_kernel>"
            "$<TARGET_FILE:kickos_arch_${KICKOS_ARCH}>"
            "$<TARGET_FILE:kickos_chip_${KICKOS_CHIP}>")
  set_tests_properties(kernel_got PROPERTIES TIMEOUT 60 LABELS host)
endif()

# --- Chip backend (startup + linker script + clocks + console) --------------
if(KICKOS_CHIP AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}")
  file(GLOB _chip_src CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}/*.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}/*.S")

  # First in the archive, which the link takes in member order: a script that places .text.init
  # first puts the entry at the image's base.
  set(_chip_entry "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}/startup.S")
  if(_chip_entry IN_LIST _chip_src)
    list(REMOVE_ITEM _chip_src "${_chip_entry}")
    list(PREPEND _chip_src "${_chip_entry}")
  endif()

  # class/ is compiled once, on its own bare include path, as the leaf's objects below.
  list(FILTER _chip_src EXCLUDE REGEX "/class/")

  # The PMSAv8 backend (a v8-M chip file's pmsav8 unit) goes into the chip archive, never the
  # armv7m arch list: v6-M/v7-M must never link it, and from the chip archive its
  # kickos_arch_mpu_commit wins over the arch fallback.
  if(KICKOS_HAVE_MPU AND KICKOS_ARM_PMSAV8_SOURCE)
    list(APPEND _chip_src "${KICKOS_ARM_PMSAV8_SOURCE}")
  endif()

  # The chip file's `family` names TUs several chips share (a vendor family's bodies, the
  # semihosting console). They are compiled into this chip's archive, once per chip, against the
  # chip's own family_map.h and regs/, so every per-part value stays a compile-time constant.
  # They must not get an archive of their own: the chip linker scripts select .data/.bss by
  # archive:member, so a new archive falls through to the app catch-all, and a family may
  # straddle two ISAs (RP2040 armv6m, RP2350 armv7m).
  foreach(_family_src IN LISTS KICKOS_CHIP_FAMILY_SOURCES)
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_family_src}")
      message(FATAL_ERROR
        "KickOS: platform/${KICKOS_CHIP}/chip.yaml's family names arch/${_family_src}, which "
        "does not exist.")
    endif()
    list(APPEND _chip_src "${CMAKE_CURRENT_SOURCE_DIR}/${_family_src}")
  endforeach()

  # boot2.S is a second-stage loader the boot ROM CRC-checks, so it is linked to a raw binary,
  # checksummed, and re-emitted as a .boot2 data blob instead of being compiled into the
  # archive.
  set(_boot2_src "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}/boot2.S")
  if(EXISTS "${_boot2_src}")
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(_boot2_tool "${PROJECT_SOURCE_DIR}/cmake/${KICKOS_CHIP}_checksum.py")
    set(_boot2_sym "g_${KICKOS_CHIP}_boot2")       # data blob label (checksum tool)
    set(_boot2_entry "_${KICKOS_CHIP}_boot2_entry") # code entry in boot2.S
    if(NOT EXISTS "${_boot2_tool}")
      message(FATAL_ERROR "KickOS: ${KICKOS_CHIP} ships boot2.S but no checksum "
        "tool at ${_boot2_tool}")
    endif()
    list(REMOVE_ITEM _chip_src "${_boot2_src}")
    set(_boot2_ld "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}/boot2.ld")
    set(_boot2_elf "${CMAKE_CURRENT_BINARY_DIR}/${KICKOS_CHIP}_boot2.elf")
    set(_boot2_bin "${CMAKE_CURRENT_BINARY_DIR}/${KICKOS_CHIP}_boot2.bin")
    set(_boot2_gen "${CMAKE_CURRENT_BINARY_DIR}/${KICKOS_CHIP}_boot2_checksummed.S")
    # boot2.ld caps the loader at 252 bytes. -T goes through the driver: the newlib toolchain
    # injects no default script, so boot2.ld applies alone.
    add_custom_command(
      OUTPUT "${_boot2_bin}"
      COMMAND ${CMAKE_C_COMPILER} ${KICKOS_MCPU_FLAGS} -mthumb
              -nostdlib -nostartfiles -Wl,--entry=${_boot2_entry}
              -Wl,--orphan-handling=error
              -T "${_boot2_ld}" "${_boot2_src}" -o "${_boot2_elf}"
      COMMAND ${CMAKE_OBJCOPY} -O binary "${_boot2_elf}" "${_boot2_bin}"
      DEPENDS "${_boot2_src}" "${_boot2_ld}"
      COMMENT "boot2: assembling ${KICKOS_CHIP} second stage -> raw binary"
      VERBATIM)
    add_custom_command(
      OUTPUT "${_boot2_gen}"
      COMMAND ${Python3_EXECUTABLE} "${_boot2_tool}" "${_boot2_bin}" "${_boot2_gen}"
      DEPENDS "${_boot2_bin}" "${_boot2_tool}"
      COMMENT "boot2: CRC-checksumming ${KICKOS_CHIP} second stage"
      VERBATIM)
    list(APPEND _chip_src "${_boot2_gen}")
    # Nothing references the .boot2 blob, so the chip script forces it in from the chip
    # archive: KEEP only protects an object already included.
    set(KICKOS_BOOT2_FORCE_SYMBOL "${_boot2_sym}")
  endif()

  add_library(kickos_chip_${KICKOS_CHIP} STATIC ${_chip_src})
  kickos_apply_freestanding(kickos_chip_${KICKOS_CHIP})
  if(KICKOS_HAVE_ASPACE)
    kickos_privatise_runtime(kickos_chip_${KICKOS_CHIP})
    # Reset_Handler references the app-half bounds __kickos_appbss_start/_end. The path is
    # absolute to match the glob.
    kickos_split_image_tu(kickos_chip_${KICKOS_CHIP}
      "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}/chip_${KICKOS_CHIP}.cc")
  endif()
  # The M7 D-cache is safe only while the M7 is single-core with no DMA: an M4 or DMA driver
  # must add clean/invalidate maintenance around its buffers. A bus master's block, a USB
  # device console's, is coherent only through KOS_MEM_NOCACHE reaching both of its grants.
  option(KICKOS_IMXRT_DCACHE "imxrt1062: enable the Cortex-M7 L1 D-cache" ON)
  if(KICKOS_CHIP STREQUAL "imxrt1062" AND NOT KICKOS_IMXRT_DCACHE)
    message(WARNING
      "KickOS: the Cortex-M7 L1 D-cache is OFF on this image, which costs about 6x on IPC "
      "(measured: 61124 ns per call/reply round-trip with it on, 363005 ns with it off). "
      "Code executes XIP from FlexSPI, so literal pools and .rodata are data reads that "
      "reach external QSPI flash with the cache off.")
  endif()
  if(KICKOS_CHIP STREQUAL "imxrt1062" AND KICKOS_IMXRT_DCACHE)
    target_compile_definitions(kickos_chip_${KICKOS_CHIP} PRIVATE KICKOS_IMXRT_DCACHE=1)
  endif()
  target_include_directories(kickos_chip_${KICKOS_CHIP} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/${KICKOS_ARCH}/include"
    # A chip has no regs.h of its own: #include "regs.h" resolves to <family>/common/regs.h.
    "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/common"
    "${CMAKE_CURRENT_SOURCE_DIR}/common"
    "${CMAKE_CURRENT_SOURCE_DIR}/../kernel/include"
    # kickos/sys/abi.h, for the KOS_PSTATE_* selector arch_cpu_clock_set takes. It pulls
    # errno.h from kickos_system.
    "${CMAKE_CURRENT_SOURCE_DIR}/../user/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../system/include"
    # rtt.h, for an arch_shutdown that dumps the telemetry ring (mps2).
    "${CMAKE_CURRENT_SOURCE_DIR}/../lib/include")
  target_include_directories(kickos_chip_${KICKOS_CHIP} PRIVATE "${PROJECT_BINARY_DIR}/generated/chip")
  # Appended after the list above: a chip directory ahead of <family>/common would shadow
  # regs.h for every source in this archive. Only the configured chip's directory is on this
  # path, so a family TU's #include "regs/<periph>.h" resolves to that chip's copy.
  if(KICKOS_CHIP_FAMILY_DIR)
    target_include_directories(kickos_chip_${KICKOS_CHIP} PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_CHIP_FAMILY_DIR}"
      "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}")
  endif()
  kickos_export_targets(kickos_chip_${KICKOS_CHIP})

  # --- Class-driver leaf -------------------------------------------------------
  # <family>/chip/<chip>/class/ holds register logic shared by the kernel and an unprivileged
  # driver: a freestanding, stateless leaf (POD and free functions taking an explicit base, no
  # ctor/dtor, no mutable static). The same objects go into the chip archive, for the kernel,
  # and into kickos_class_<chip>, for a driver, so they carry no writable state, and they build
  # on a bare include path: repo include/ and this chip's register directory, never
  # kernel/include.
  set(_class_dir
    "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}/class")
  if(EXISTS "${_class_dir}")
    file(GLOB _class_src CONFIGURE_DEPENDS "${_class_dir}/*.cc")
    add_library(kickos_class_${KICKOS_CHIP}_objects OBJECT ${_class_src})
    kickos_apply_freestanding(kickos_class_${KICKOS_CHIP}_objects)
    target_include_directories(kickos_class_${KICKOS_CHIP}_objects PRIVATE
      "${PROJECT_SOURCE_DIR}/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}"
      "${PROJECT_BINARY_DIR}/generated/chip")
    add_library(kickos_class_${KICKOS_CHIP} STATIC
      $<TARGET_OBJECTS:kickos_class_${KICKOS_CHIP}_objects>)
    target_include_directories(kickos_class_${KICKOS_CHIP} PUBLIC
      "$<BUILD_INTERFACE:${_class_dir}>"
      "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
    kickos_export_targets(kickos_class_${KICKOS_CHIP})
    install(DIRECTORY "${_class_dir}/" DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
            FILES_MATCHING PATTERN "*.h")
    target_sources(kickos_chip_${KICKOS_CHIP} PRIVATE
      $<TARGET_OBJECTS:kickos_class_${KICKOS_CHIP}_objects>)
    target_include_directories(kickos_chip_${KICKOS_CHIP} PRIVATE "${_class_dir}")
  endif()

  # boards/<board>/<chip>.ld overrides the chip's script. It keeps the <chip>.ld name so the
  # INSTALL_INTERFACE -T path stays board-independent.
  set(_ld "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}/${KICKOS_CHIP}.ld")
  if(EXISTS "${PROJECT_SOURCE_DIR}/boards/${KICKOS_BOARD}/${KICKOS_CHIP}.ld")
    set(_ld "${PROJECT_SOURCE_DIR}/boards/${KICKOS_BOARD}/${KICKOS_CHIP}.ld")
  endif()
  set(_ld_stack_defs -DKICKOS_LIBC_REENT=${KICKOS_LIBC_REENT}
                     -DKICKOS_USER_STACK_SIZE=${KICKOS_USER_STACK_SIZE}
                     -DKICKOS_ROOT_STACK_SIZE=${KICKOS_ROOT_STACK_SIZE}
                     -DKICKOS_MIN_STACK_SIZE=${KICKOS_MIN_STACK_SIZE})
  # A chip may ship no script: x86_64 is a PE32+ UEFI image linked by its own `ld -m i386pep`
  # command, not through the driver the -T below reaches.
  if(EXISTS "${_ld}")
    # The generated script keeps the <chip>.ld name for the INSTALL_INTERFACE -T path.
    set(_ld_gen "${CMAKE_CURRENT_BINARY_DIR}/${KICKOS_CHIP}.ld")
    set(_ld_defs -DKICKOS_HAVE_MPU=${KICKOS_HAVE_MPU})
    list(APPEND _ld_defs "-I${PROJECT_BINARY_DIR}/generated/chip")
    # Objects nothing references that the chip's script KEEPs, so it forces them in.
    if(KICKOS_BOOT2_FORCE_SYMBOL)
      list(APPEND _ld_defs -DKICKOS_BOOT2_FORCE_SYMBOL=${KICKOS_BOOT2_FORCE_SYMBOL})
    endif()
    if(KICKOS_IMAGE_EMBED)
      list(APPEND _ld_defs -DKICKOS_IMAGE_EMBED=1)
    else()
      list(APPEND _ld_defs -DKICKOS_IMAGE_EMBED=0)
    endif()
    # Whether the final link places the init's image and each declared task's beside the kernel,
    # and the protection unit's region rule an image's window is shaped to. An embedded image is
    # a program the kernel's link holds, which no script of the chip places.
    if(NOT KICKOS_IMAGE_EMBED)
      list(APPEND _ld_defs -DKICKOS_IMAGES_PLACED=1)
    else()
      list(APPEND _ld_defs -DKICKOS_IMAGES_PLACED=0)
    endif()
    if(DEFINED KICKOS_CHIP_REGION_GRANULE)
      list(APPEND _ld_defs -DKICKOS_CHIP_REGION_GRANULE=${KICKOS_CHIP_REGION_GRANULE}
                           -DKICKOS_CHIP_REGION_POW2=${KICKOS_CHIP_REGION_POW2})
    endif()
    # The kernel-side archives a script's closed-set selectors name.
    list(APPEND _ld_defs -DKICKOS_LD_ARCH_LIB=libkickos_arch_${KICKOS_ARCH}.a
                         -DKICKOS_LD_CHIP_LIB=libkickos_chip_${KICKOS_CHIP}.a)
    # A chip whose boot handshake needs storage outside .bss carves it per hart, so its script
    # must know the count; at one core the carve is absent rather than empty.
    list(APPEND _ld_defs -DKICKOS_NUM_CORES=${KICKOS_NUM_CORES})
    # Both nodes' scripts derive this image's base and the shared region from one geometry.
    list(APPEND _ld_defs -DKICKOS_AMP_OWN_IMAGE=${KICKOS_AMP_OWN_IMAGE})
    if(KICKOS_AMP_OWN_IMAGE)
      list(APPEND _ld_defs
        -DKICKOS_AMP_PARTITION_BASE=${KICKOS_AMP_PARTITION_BASE}
        -DKICKOS_AMP_IMAGE_OFFSET=${KICKOS_AMP_IMAGE_OFFSET}
        -DKICKOS_AMP_IMAGE_SIZE=${KICKOS_AMP_IMAGE_SIZE}
        -DKICKOS_AMP_SLICES_SIZE=${KICKOS_AMP_SLICES_SIZE}
        -DKICKOS_AMP_SHARED_SIZE=${KICKOS_AMP_SHARED_SIZE}
        -DKICKOS_AMP_USER_SHARE_SIZE=${_amp_user_share}
        -DKICKOS_AMP_NODES=${KICKOS_AMP_NODES}
        -DKICKOS_AMP_NODE_ID=${KICKOS_AMP_NODE_ID})
      # The second span, for a part whose text does not live where its data does. Zero on
      # every part that partitions one aperture, and its script never reads them.
      list(APPEND _ld_defs
        -DKICKOS_AMP_TEXT_BASE=${KICKOS_AMP_TEXT_BASE}
        -DKICKOS_AMP_TEXT_SHARE=${KICKOS_AMP_TEXT_SHARE})
    endif()
    # KICKOS_TLS_FIT_ASSERT reads the knob, the stride and the arch's ABI bias, scraped from
    # the context.h the compiler reads so the two cannot disagree.
    if(KICKOS_TLS)
      list(APPEND _ld_defs -DKICKOS_TLS=1)
      set(_tls_tcb_hdr "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/${KICKOS_ARCH}/include/kickos/arch/context.h")
      if(NOT EXISTS "${_tls_tcb_hdr}")
        message(FATAL_ERROR "KickOS: no ${_tls_tcb_hdr} to read KICKOS_ARCH_TLS_TCB from")
      endif()
      file(STRINGS "${_tls_tcb_hdr}" _tls_tcb_line REGEX "^#define[ \t]+KICKOS_ARCH_TLS_TCB[ \t]+[0-9]+")
      if(_tls_tcb_line STREQUAL "")
        message(FATAL_ERROR
          "KickOS: ${_tls_tcb_hdr} defines no KICKOS_ARCH_TLS_TCB, so the link cannot check "
          "that a thread_local template fits one stride.")
      endif()
      string(REGEX REPLACE "^#define[ \t]+KICKOS_ARCH_TLS_TCB[ \t]+([0-9]+).*" "\\1" _tls_tcb "${_tls_tcb_line}")
      list(APPEND _ld_defs -DKICKOS_ARCH_TLS_TCB=${_tls_tcb} -DKICKOS_TLS_STRIDE=${_tls_stride}
                           -DKICKOS_STACK_ALIGN=${KICKOS_STACK_ALIGN})
      # What the arch's <kickos/arch/idle_floor.h> reads.
      list(APPEND _ld_defs -DKICKOS_TLS_FROM_SP=${KICKOS_TLS_FROM_SP}
                           -DKICKOS_IDLE_STACK_SIZE=${KICKOS_IDLE_STACK_SIZE}
                           -DKICKOS_KERNEL_CORES=${KICKOS_KERNEL_CORES})
    else()
      list(APPEND _ld_defs -DKICKOS_TLS=0)
    endif()
    # KICKOS_TLS_CARVE_ASSERT's stacks and floors, and whether a pool thread's stack gives its
    # libc state below the TLS block (KICKOS_REENT_CARVE_OF).
    list(APPEND _ld_defs ${_ld_stack_defs})
    # Unset keeps the chip script's freestanding default; a full-C++ build needs a larger
    # window for the heap and libstdc++/unwind state.
    # Room an enforcing script keeps for kernel .data/.bss below the pow2-aligned app window.
    # A kernel .bss past the chip default raises it here, or a whole window of arena is lost to
    # the alignment.
    if(DEFINED KICKOS_KERNEL_DATA_RESERVE)
      list(APPEND _ld_defs -DKICKOS_KERNEL_DATA_RESERVE=${KICKOS_KERNEL_DATA_RESERVE})
    endif()
    # Opt-in link-time heap floor: the .ld asserts at least this many bytes are available.
    # Undefined by default, so a too-small heap is a runtime bump failure, not a link error.
    if(DEFINED KICKOS_HEAP_MIN)
      list(APPEND _ld_defs -DKICKOS_HEAP_MIN=${KICKOS_HEAP_MIN})
    endif()
    # KICKOS_BOOT_ARENA_ASSERT: the arena must hold kmain's idle and root stacks including the
    # alignment padding the bump allocator pays. A .ld without the assert fails the configure.
    include("${PROJECT_SOURCE_DIR}/cmake/boot_arena.cmake")
    kickos_boot_arena_defs("${_ld}" _boot_defs)
    list(APPEND _ld_defs ${_boot_defs})
    # Preprocessed at configure, so the readers below see the script the link reads, every
    # macro expanded. The script is the forced include so that app_window.ld.h follows it,
    # binding every script whatever that script includes.
    set(_ld_cpp ${CMAKE_C_COMPILER} -E -P -x c ${_ld_defs}
                "-I${CMAKE_CURRENT_SOURCE_DIR}/common"
                "-I${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/common"
                # An arch may state a geometry both its own code and a chip's script read.
                "-I${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/${KICKOS_ARCH}/include"
                -include "${_ld}" "${CMAKE_CURRENT_SOURCE_DIR}/common/app_window.ld.h")
    execute_process(COMMAND ${_ld_cpp} -DKICKOS_IMAGE_PROGRAM=0
                            -MD -MF "${_ld_gen}.d" -MQ "${_ld_gen}" -o "${_ld_gen}.new"
                    RESULT_VARIABLE _rc ERROR_VARIABLE _err)
    if(_rc EQUAL 0)
      # -dU lists each macro expanded, nested ones included, or tested by #ifdef/defined().
      execute_process(COMMAND ${_ld_cpp} -DKICKOS_IMAGE_PROGRAM=0 -dU -o "${_ld_gen}.macros"
                      RESULT_VARIABLE _rc ERROR_VARIABLE _err)
    endif()
    # Where images are embedded, the same script in its program form links each image at the
    # fixed user base, and the required macros are those of both forms.
    set(_ld_program "${CMAKE_CURRENT_BINARY_DIR}/${KICKOS_CHIP}.program.ld")
    if(_rc EQUAL 0 AND KICKOS_IMAGE_EMBED)
      execute_process(COMMAND ${_ld_cpp} -DKICKOS_IMAGE_PROGRAM=1 -o "${_ld_program}.new"
                      RESULT_VARIABLE _rc ERROR_VARIABLE _err)
      if(_rc EQUAL 0)
        execute_process(COMMAND ${_ld_cpp} -DKICKOS_IMAGE_PROGRAM=1 -dU
                                -o "${_ld_program}.macros"
                        RESULT_VARIABLE _rc ERROR_VARIABLE _err)
      endif()
    endif()
    # Where the final link places the init's image and each task's, the image template
    # tools/image-link.py instantiates per image of each link: the chip's own beside its script,
    # or its family's.
    set(_ld_template "")
    if(_rc EQUAL 0 AND NOT KICKOS_IMAGE_EMBED)
      set(_ld_dir "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/chip/${KICKOS_CHIP}")
      set(_ld_template_src "${_ld_dir}/${KICKOS_CHIP}.image.ld")
      if(NOT EXISTS "${_ld_template_src}")
        set(_ld_template_src "${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/common/image.ld")
      endif()
      if(NOT EXISTS "${_ld_template_src}")
        message(FATAL_ERROR "KickOS: ${KICKOS_CHIP} links an image per declared task and has no "
          "image template: neither ${_ld_dir}/${KICKOS_CHIP}.image.ld nor ${_ld_template_src}")
      endif()
      set(_ld_template "${CMAKE_CURRENT_BINARY_DIR}/${KICKOS_CHIP}.image.ld")
      execute_process(COMMAND ${CMAKE_C_COMPILER} -E -P -x c ${_ld_defs} -DKICKOS_LD_TEMPLATE=1
                              -DKICKOS_IMAGE_PROGRAM=0
                              "-I${CMAKE_CURRENT_SOURCE_DIR}/common"
                              "-I${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/common"
                              "-I${CMAKE_CURRENT_SOURCE_DIR}/${KICKOS_ARCH_FAMILY}/${KICKOS_ARCH}/include"
                              "-I${_ld_dir}"
                              -MD -MF "${_ld_template}.d" -MQ "${_ld_template}"
                              "${_ld_template_src}" -o "${_ld_template}.new"
                      RESULT_VARIABLE _rc ERROR_VARIABLE _err)
      if(_rc EQUAL 0)
        file(COPY_FILE "${_ld_template}.new" "${_ld_template}" ONLY_IF_DIFFERENT)
        file(REMOVE "${_ld_template}.new")
        file(READ "${_ld_template}.d" _ld_template_deps)
        string(APPEND _ld_template_deps "\n")
      endif()
    endif()
    if(NOT _rc EQUAL 0)
      message(FATAL_ERROR "KickOS: preprocessing ${_ld} failed:\n${_err}")
    endif()
    file(COPY_FILE "${_ld_gen}.new" "${_ld_gen}" ONLY_IF_DIFFERENT)
    file(REMOVE "${_ld_gen}.new")
    if(KICKOS_IMAGE_EMBED)
      file(COPY_FILE "${_ld_program}.new" "${_ld_program}" ONLY_IF_DIFFERENT)
      file(REMOVE "${_ld_program}.new")
    endif()
    # The depfile is make syntax: `\ ` is a space in a path, `$$` a dollar, `\#` a hash, and a
    # backslash before a newline continues the line. Configure outputs are regenerated with the
    # configure, so only sources re-run it.
    file(READ "${_ld_gen}.d" _ld_deps)
    if(_ld_template)
      string(REGEX REPLACE "^[^ ]*: *" " " _ld_template_deps "${_ld_template_deps}")
      string(APPEND _ld_deps " ${_ld_template_deps}")
    endif()
    string(REPLACE "\\\n" " " _ld_deps "${_ld_deps}")
    string(REPLACE "\\ " "<kickos-space>" _ld_deps "${_ld_deps}")
    string(REPLACE "$$" "$" _ld_deps "${_ld_deps}")
    string(REPLACE "\\#" "#" _ld_deps "${_ld_deps}")
    string(REGEX REPLACE "^[^ ]*: *" "" _ld_deps "${_ld_deps}")
    string(REGEX REPLACE "[ \t\r\n]+" ";" _ld_deps "${_ld_deps}")
    foreach(_dep IN LISTS _ld_deps)
      string(REPLACE "<kickos-space>" " " _dep "${_dep}")
      if(_dep STREQUAL "")
        continue()
      endif()
      cmake_path(IS_PREFIX PROJECT_BINARY_DIR "${_dep}" NORMALIZE _dep_generated)
      if(NOT _dep_generated)
        set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_dep}")
      endif()
    endforeach()

    file(READ "${_ld_gen}.macros" _ld_macros)
    if(KICKOS_IMAGE_EMBED)
      file(READ "${_ld_program}.macros" _ld_program_macros)
      string(APPEND _ld_macros "\n${_ld_program_macros}")
    endif()
    set(_ld_required KICKOS_CODE_DEBRIS_SECTIONS KICKOS_NONALLOC_SECTIONS
                     KICKOS_STATIC_RELOC_ASSERT KICKOS_TLS_TEMPLATE KICKOS_TLS_FIT_ASSERT)
    # rxv3 alone has no TLS sections for the fit assert to read: its thread_local is an emutls
    # control block, and only its own script can name the span they are gathered into.
    if(KICKOS_ARCH STREQUAL "rxv3")
      list(APPEND _ld_required KICKOS_TLS_EMUTLS_ASSERT)
    endif()
    # Idle's thread-local carve, where the thread pointer is seated.
    if(KICKOS_TLS AND NOT KICKOS_TLS_FROM_SP)
      list(APPEND _ld_required KICKOS_TLS_IDLE_ASSERT)
    endif()
    if(KICKOS_ARCH STREQUAL "armv7m")
      list(APPEND _ld_required KICKOS_KERNEL_CTORS_NONE_ASSERT)
    endif()
    foreach(_m IN LISTS _ld_required)
      if(NOT "${_ld_macros}" MATCHES "(^|\n)#define ${_m}[ (]")
        message(FATAL_ERROR
          "KickOS: ${_ld} does not invoke ${_m}. Every image links with "
          "--orphan-handling=error, so an input section no rule names is a link failure. "
          "Include <sections.ld.h> and invoke KICKOS_CODE_DEBRIS_SECTIONS inside the output "
          "section holding .text, KICKOS_NONALLOC_SECTIONS as the last statement in SECTIONS, "
          "and KICKOS_STATIC_RELOC_ASSERT() beside the other asserts.")
      endif()
    endforeach()

    # The static regions arch_domain_static_regions seats in root's region set: each window
    # the script carves, an uncarved one being stated as 0.
    file(READ "${_ld_gen}" _ld_txt)
    set(_root_statics 0)
    foreach(_w code appdata)
      string(REGEX MATCHALL "__kickos_${_w}_start *=[^=;][^;]*" _ld_sets "${_ld_txt}")
      foreach(_set IN LISTS _ld_sets)
        if(NOT _set MATCHES "= *0 *$")
          math(EXPR _root_statics "${_root_statics} + 1")
          break()
        endif()
      endforeach()
    endforeach()
    set_property(GLOBAL PROPERTY KICKOS_ROOT_STATIC_REGIONS "${_root_statics}")
    # The `kickos` INTERFACE's INSTALL_INTERFACE -T points at this copy.
    install(FILES "${_ld_gen}" DESTINATION "${CMAKE_INSTALL_LIBDIR}/kickos")
    set(KICKOS_LINKER_SCRIPT "${_ld_gen}" PARENT_SCOPE)
    if(_ld_template)
      install(FILES "${_ld_template}" DESTINATION "${CMAKE_INSTALL_LIBDIR}/kickos")
      set(KICKOS_IMAGE_TEMPLATE "${_ld_template}" PARENT_SCOPE)
    endif()
    if(KICKOS_IMAGE_EMBED)
      install(FILES "${_ld_program}" DESTINATION "${CMAKE_INSTALL_LIBDIR}/kickos")
      set(KICKOS_PROGRAM_SCRIPT "${_ld_program}" PARENT_SCOPE)
    endif()
  elseif(KICKOS_ARCH STREQUAL "x86_64" AND KICKOS_IMAGE_EMBED)
    # The kernel's PE32+ script is not preprocessed; a program's ELF script is, and ships as
    # that script's program form beside it.
    set(_ld "${CMAKE_CURRENT_SOURCE_DIR}/x86/x86_64/program.ld")
    set(_ld_program "${CMAKE_CURRENT_BINARY_DIR}/pe_image.program.ld")
    set(_ld_defs -DKICKOS_TLS=0 -DKICKOS_IMAGES_PLACED=0 ${_ld_stack_defs})
    if(DEFINED KICKOS_HEAP_MIN)
      list(APPEND _ld_defs -DKICKOS_HEAP_MIN=${KICKOS_HEAP_MIN})
    endif()
    execute_process(COMMAND ${CMAKE_C_COMPILER} -E -P -x c ${_ld_defs}
                            "-I${CMAKE_CURRENT_SOURCE_DIR}/common"
                            "-I${CMAKE_CURRENT_SOURCE_DIR}/x86/x86_64/include"
                            "${_ld}" -o "${_ld_program}.new"
                    RESULT_VARIABLE _rc ERROR_VARIABLE _err)
    if(NOT _rc EQUAL 0)
      message(FATAL_ERROR "KickOS: preprocessing ${_ld} failed:\n${_err}")
    endif()
    file(COPY_FILE "${_ld_program}.new" "${_ld_program}" ONLY_IF_DIFFERENT)
    file(REMOVE "${_ld_program}.new")
    set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
      "${_ld}" "${CMAKE_CURRENT_SOURCE_DIR}/common/sections.ld.h"
      "${CMAKE_CURRENT_SOURCE_DIR}/x86/x86_64/include/kickos/arch/program_base.h")
    install(FILES "${_ld_program}" DESTINATION "${KICKOS_CMAKE_DIR}")
    set(KICKOS_PROGRAM_SCRIPT "${_ld_program}" PARENT_SCOPE)
  endif()
endif()

# Where the kernel shares the program's link, its archives may not name a C++ allocation
# operator, which the program's libstdc++ would answer with a heap allocation. A translating
# backend runs this leg inside kernel_got.
if(KICKOS_BUILD_TESTS AND NOT KICKOS_HAVE_ASPACE)
  set(_alloc_scan "$<TARGET_FILE:kickos_kernel>" "$<TARGET_FILE:kickos_arch_${KICKOS_ARCH}>"
                  "$<TARGET_FILE:kickos_lib>")
  if(TARGET kickos_chip_${KICKOS_CHIP})
    list(APPEND _alloc_scan "$<TARGET_FILE:kickos_chip_${KICKOS_CHIP}>")
  endif()
  add_test(
    NAME    kernel_alloc
    COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_kernel_got.sh" --alloc-only
            "${CMAKE_READELF}" "${CMAKE_NM}" ${_alloc_scan})
  set_tests_properties(kernel_alloc PROPERTIES TIMEOUT 60 LABELS host)
endif()
