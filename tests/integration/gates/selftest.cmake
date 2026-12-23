# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The gates riding `selftest`. Two kinds: the TAP suite booted per board, and the host readers
# that inspect the linked image and the archives it chose its definitions from. The second kind
# takes selftest because it is the image that links the widest set of them.

if(NOT TARGET selftest)
  return()
endif()

# What the app recorded about itself: the arm count each image plans, and the ELF and map this
# link actually produced. Read off the target rather than restated here, so nothing on the test
# side can drift from what was built.
get_target_property(_selftest_elf selftest KICKOS_IMAGE_ELF)
get_target_property(_selftest_map selftest KICKOS_IMAGE_MAP)
get_target_property(_selftest_arms selftest KICKOS_TAP_ARMS)

# The selftest creates no exception, so no image of it links the exception runtime.
if(NOT KICKOS_ARCH STREQUAL "sim")
  get_property(_selftest_eh_images GLOBAL PROPERTY KICKOS_SELFTEST_IMAGES)
  foreach(_img IN LISTS _selftest_eh_images)
    get_target_property(_img_map ${_img} KICKOS_IMAGE_MAP)
    add_test(NAME ${_tag}_${_img}_no_eh_runtime
      COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_no_eh_runtime.sh" "${_img_map}")
    kickos_host_gate(${_tag}_${_img}_no_eh_runtime TIMEOUT 60)
  endforeach()
endif()

include("${PROJECT_SOURCE_DIR}/tests/integration/selftest_partials.cmake")

# The expected-skip list every gate below carries; checked by name in
# tests/integration/check_tap_stream.sh.
set(KICKOS_EXPECT_SKIPS "")
# Every arm whose pass rests on two threads' relative progress, or on one thread being denied
# the CPU by another. The claim is a single-core one (main.cc, TAP_SKIP_ONE_CORE_ORDER) and the
# invariants behind these arms are still checked on every one-core preset in the fleet.
if(KICKOS_KERNEL_CORES GREATER 1)
  list(APPEND KICKOS_EXPECT_SKIPS
    fifo_order preempt_on_ready irq_thread_ctx sleep_order
    mutex_pi_donation mutex_chain_boost mutex_multi_held mutex_deadlock
    prio_self_raise_lower prio_self_boosted
    reply_abandoned_cap call_timeout_revert call_infoless_revert call_close_reply
    call_donation_hold call_donation_slow call_donation_pending
    reply_recv_notify reply_recv_notify_park
    cap_reply_bound_fast cap_reply_bound_slow thread_slay_timeout
    mutex_owner_died_nowaiter image_preempts_creator)
endif()


# The isolated-core mask, normalised: the knob is hex text, which `if(... EQUAL 0)` does not
# read as a number.
set(_selftest_isolated 0)
if(DEFINED KICKOS_ISOLATED_CORES AND NOT KICKOS_ISOLATED_CORES STREQUAL "")
  math(EXPR _selftest_isolated "${KICKOS_ISOLATED_CORES} | 0")
endif()
# Four placement arms assert something about an ISOLATED core, and a posture that isolates
# none has no such core to assert it of. They run on qemu-arm64's smpiso variant.
if(KICKOS_KERNEL_CORES GREATER 1 AND _selftest_isolated EQUAL 0)
  list(APPEND KICKOS_EXPECT_SKIPS
    isolated_unpinned_never isolated_unpin_excludes
    isolated_takes_pinned isolated_mixed_mask_ok)
endif()

# migrate_running moves a spinner off a core above the boot core and onto the boot core, so it
# counts the cores in [1, KICKOS_KERNEL_CORES) that the isolated mask does not name. DERIVED
# and not a posture list: the arm scans exactly this set and takes the first it finds. Core 0,
# the destination, is one no image may isolate.
set(_selftest_movable 0)
if(KICKOS_KERNEL_CORES GREATER 1)
  math(EXPR _selftest_top "${KICKOS_KERNEL_CORES} - 1")
  foreach(_c RANGE 1 ${_selftest_top})
    math(EXPR _selftest_c_iso "(${_selftest_isolated} >> ${_c}) & 1")
    if(_selftest_c_iso EQUAL 0)
      math(EXPR _selftest_movable "${_selftest_movable} + 1")
    endif()
  endforeach()
endif()
if(KICKOS_KERNEL_CORES GREATER 1 AND _selftest_movable LESS 1)
  list(APPEND KICKOS_EXPECT_SKIPS migrate_running)
endif()

# The instances of stpeer the whole suite's composition declares, the tasks an arm may create.
# A cut suite's image declares its own (KICKOS_SELFTEST_PEERS on each image).
get_target_property(_selftest_peers selftest KICKOS_SELFTEST_PEERS)
get_target_property(_selftest_workers selftest KICKOS_SELFTEST_WORKERS)
get_target_property(_selftest_peer_workers selftest KICKOS_SELFTEST_PEER_WORKERS)

# Every arm that asks a pool for more than this posture provisions, by what the arm itself asks
# for (tests/static/selftest_demands.py): the workers beside main, the peers, the IRQ lines main's
# task may bind, the capability slots beside the seated ones, and the objects of each kind main's
# task budget leaves. main's budgets and table width are the ones its composition states,
# recorded on the image.
foreach(_selftest_kind IRQ_BINDINGS ENDPOINTS NOTIFICATIONS CAP_WIDTH)
  get_target_property(_selftest_${_selftest_kind} selftest KICKOS_SELFTEST_${_selftest_kind})
  if(NOT "${_selftest_${_selftest_kind}}" MATCHES "^[0-9]+$")
    message(FATAL_ERROR
      "selftest: the image records no ${_selftest_kind} figure of main's from its composition")
  endif()
endforeach()
# The guards an arm's registration sits under, as the compiler sees them.
set(_selftest_guards --config "KICKOS_KERNEL_CORES=${KICKOS_KERNEL_CORES}"
                     --config KICKOS_SELFTEST_PEER=0)
foreach(_selftest_knob KICKOS_HAVE_ASPACE KICKOS_HAVE_MPU KICKOS_MEMORY_ENFORCED
        KICKOS_FAULT_ISOLATION KICKOS_AMP_NODE KICKOS_AMP_OWN_IMAGE)
  set(_selftest_on 0)
  if(${_selftest_knob})
    set(_selftest_on 1)
  endif()
  list(APPEND _selftest_guards --config "${_selftest_knob}=${_selftest_on}")
endforeach()
find_package(Python3 COMPONENTS Interpreter REQUIRED)
# <peers> <workers> <peer_workers> <out>: the arms short of this posture in an image declaring
# <peers>, whose main seats <workers> beside its entry and each peer <peer_workers>. main's table
# holds before any arm runs the reserved slots and the crossings its composition names,
# delegated from the first dynamic index and at most one per partition port, and its handle on
# stpeer where it declares a peer.
function(_selftest_pool_short peers workers peer_workers out)
  math(EXPR _seated "${KICKOS_CAP_FIRST_DYNAMIC} + ${KICKOS_AMP_PORT_COUNT}")
  if(peers GREATER 0)
    math(EXPR _seated "${_seated} + 1")
  endif()
  _selftest_main_caps("${_selftest_CAP_WIDTH}" "${_seated}" _selftest_caps)
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/static/selftest_demands.py"
            "${PROJECT_SOURCE_DIR}/user/apps/common/selftest" ${_selftest_guards} --supply
            "workers=${workers}" "tasks=${peers}"
            "irqs=${_selftest_IRQ_BINDINGS}" "caps=${_selftest_caps}"
            "endpoints=${_selftest_ENDPOINTS}"
            "notifies=${_selftest_NOTIFICATIONS}"
            "peer_workers=${peer_workers}"
    OUTPUT_VARIABLE _short
    ERROR_VARIABLE _err
    RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "selftest: the arms' demands could not be read: ${_err}")
  endif()
  string(REPLACE "\n" ";" _short "${_short}")
  set(${out} "${_short}" PARENT_SCOPE)
endfunction()
_selftest_pool_short(${_selftest_peers} ${_selftest_workers} ${_selftest_peer_workers} _selftest_short)
set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             "${PROJECT_SOURCE_DIR}/tests/static/selftest_demands.py")
file(GLOB _selftest_sources "${PROJECT_SOURCE_DIR}/user/apps/common/selftest/*.cc")
set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             ${_selftest_sources})
list(APPEND KICKOS_EXPECT_SKIPS ${_selftest_short})

if(KICKOS_KERNEL_CORES GREATER 1 AND NOT KICKOS_LIBC_REENT)
  list(APPEND KICKOS_EXPECT_SKIPS reent_per_thread_cores)
endif()

# Peer-dependent arms skip when an AMP image runs alone; the merged partition gate requires them
# to run when a peer is available.
if(KICKOS_AMP_NODE AND KICKOS_AMP_OWN_IMAGE)
  list(APPEND KICKOS_EXPECT_SKIPS amp_far_call amp_far_call_held amp_far_send_held
       amp_share_crossing amp_far_share amp_far_server_gone)
  if(KICKOS_HAVE_ASPACE)
    list(APPEND KICKOS_EXPECT_SKIPS amp_far_reply_unmapped)
  endif()
  if(KICKOS_AMP_CLOCK_SHARED)
    list(APPEND KICKOS_EXPECT_SKIPS amp_far_wall)
  endif()
endif()

# Every name a permission set states must be an arm main.cc registers, or the set permits
# nothing and reads as if it did.
function(_selftest_names_known what)
  get_property(_known GLOBAL PROPERTY KICKOS_SELFTEST_ALL_ARM_NAMES)
  foreach(_name IN LISTS ARGN)
    if(NOT _name IN_LIST _known)
      message(FATAL_ERROR
        "selftest: ${what} names ${_name}, which no TAP_ADD line in "
        "user/apps/common/selftest/main.cc registers")
    endif()
  endforeach()
endfunction()

# <names> cut to the members of <keep>, once each, comma-joined into <out>.
function(_selftest_cut names keep out)
  set(_cut "")
  foreach(_name IN LISTS names)
    if(_name IN_LIST keep AND NOT _name IN_LIST _cut)
      list(APPEND _cut ${_name})
    endif()
  endforeach()
  list(JOIN _cut "," _cut)
  set(${out} "${_cut}" PARENT_SCOPE)
endfunction()

# <img>'s skip and partial sets: <skips> and <partials> cut to the arms its own regions
# register, with the partials its peers imply. The cut is by name, off the same
# region bounds that split the suite, so moving an arm across a boundary moves its permission
# with it.
function(_selftest_image_sets img skips partials out_skips out_partials)
  get_target_property(_names ${img} KICKOS_SELFTEST_ARM_NAMES)
  if(NOT _names)
    message(FATAL_ERROR "selftest: the image ${img} records no KICKOS_SELFTEST_ARM_NAMES")
  endif()
  set(_skips ${skips})
  set(_partials ${partials})
  get_target_property(_peers ${img} KICKOS_SELFTEST_PEERS)
  get_target_property(_workers ${img} KICKOS_SELFTEST_WORKERS)
  get_target_property(_peer_workers ${img} KICKOS_SELFTEST_PEER_WORKERS)
  if(_selftest_short)
    list(REMOVE_ITEM _skips ${_selftest_short})
  endif()
  _selftest_pool_short(${_peers} ${_workers} ${_peer_workers} _short)
  list(APPEND _skips ${_short})
  _selftest_derived_partials(${_peers} _derived)
  list(APPEND _partials ${_derived})
  _selftest_cut("${_skips}" "${_names}" _skips)
  _selftest_cut("${_partials}" "${_names}" _partials)
  set(${out_skips} "${_skips}" PARENT_SCOPE)
  set(${out_partials} "${_partials}" PARENT_SCOPE)
endfunction()

# The same for the arms that report PARTIAL. A PARTIAL reports `ok`, so neither the plan/case
# reconciliation nor the skip bookkeeping can see one and this by-name set is the only thing
# that can. It is NOT derivable from the arm count: the conditions below name the postures.
set(KICKOS_EXPECT_PARTIALS "")
# Above one kernel core, three tier-1 IRQ arms carry a claim about an event that must NOT happen
# (a service, a redelivery or a wake), and a non-event raises nothing to order a later read
# after, so there is no closed interval to read the result in. The one-core fleet checks them.
if(KICKOS_KERNEL_CORES GREATER 1)
  list(APPEND KICKOS_EXPECT_PARTIALS irq_mask_coalesce irq_discard irq_stale_register)
endif()
# irq_kernel_line_reserved claims the lines the kernel's own devices take (KICKOS_KERNEL_LINES),
# and on a GIC the SGIs. A chip with none has nothing to refuse.
if(NOT KICKOS_ARCH STREQUAL "armv8a" AND KICKOS_KERNEL_LINE_COUNT EQUAL 0)
  list(APPEND KICKOS_EXPECT_PARTIALS irq_kernel_line_reserved)
endif()
# periph_reg_write_unheld's held half where the build mints it no device window: the sim, and a
# translating chip the suite names no device of. QEMU `virt` has its RTC.
if((KICKOS_ARCH STREQUAL "sim" OR KICKOS_ARCH STREQUAL "armv8a"
    OR KICKOS_ARCH STREQUAL "rv64imac" OR KICKOS_ARCH STREQUAL "x86_64")
   AND NOT KICKOS_CHIP MATCHES "^virt_(arm64|rv64)$")
  list(APPEND KICKOS_EXPECT_PARTIALS periph_reg_write_unheld)
endif()
# vector_fault_contained's SIMD half, where the emulator flags an unmasked SIMD exception and
# raises no #XM, which QEMU's TCG does.
if(KICKOS_ARCH STREQUAL "x86_64")
  list(APPEND KICKOS_EXPECT_PARTIALS vector_fault_contained)
endif()
# A chip whose page entry carries no memory type maps no RAM uncached
# (arch_aspace_entry_memtype): each arm checks the refusal and leaves the uncached half.
if(KICKOS_CHIP STREQUAL "virt_rv64")
  list(APPEND KICKOS_EXPECT_PARTIALS stack_grant_refused aspace_seam task_handoff_readback
       uncached_alias_sync window_memory_ro)
  list(APPEND KICKOS_EXPECT_SKIPS mutex_retype_ends_wait)
endif()
if(KICKOS_HAVE_MPU)
  # The reserved-block spawn needs an arch_reserved_blocks entry inside an aperture.
  if(NOT DEFINED KICKOS_CHIP_RESERVED_IN_APERTURE0)
    list(APPEND KICKOS_EXPECT_PARTIALS grant_reserved)
  endif()
  # dev_window_aperture's bus master half needs a bus master the chip file marks.
  if(NOT KICKOS_ARCH STREQUAL "sim" AND NOT DEFINED KICKOS_CHIP_BUS_MASTER0)
    list(APPEND KICKOS_EXPECT_PARTIALS dev_window_aperture)
  endif()
  if(KICKOS_ARCH STREQUAL "sim")
    list(APPEND KICKOS_EXPECT_PARTIALS dev_window_exclusive)
    # The sim's pointer checks admit its whole host image, so no kernel word is refused there.
    list(APPEND KICKOS_EXPECT_PARTIALS confused_deputy endpoint_bound)
  endif()
endif()

# The threads permitted to fault, by NAME. Every other thread-fault record in the stream is an
# arm dying the wrong way, and a contained fault reconciles the plan and the case count, so this
# set is the only thing that can tell the two apart (tests/integration/check_tap_stream.sh).
set(KICKOS_EXPECT_FAULTS "")
if(KICKOS_HAVE_ASPACE AND KICKOS_FAULT_ISOLATION)
  # kernel_state_unreachable's readers and the stack arms' threads reading the guard below
  # their own stacks.
  list(APPEND KICKOS_EXPECT_FAULTS kvic pstk)
  # window_addr's sibling, reading the window its holder took with it at exit.
  if(KICKOS_CHIP STREQUAL "virt_arm64" OR KICKOS_CHIP STREQUAL "virt_rv64"
     OR KICKOS_CHIP STREQUAL "q35")
    list(APPEND KICKOS_EXPECT_FAULTS was)
  endif()
  # port_window's COM2 holder reaching the CMOS data port, and its index writer, and
  # vector_fault_contained's two victims, an unmasked x87 and an unmasked SIMD divide by zero.
  if(KICKOS_ARCH STREQUAL "x86_64")
    list(APPEND KICKOS_EXPECT_FAULTS pwb pwi vfmf vfxm)
  endif()
  # el0_control_bits' victims: an EL0 DAIF write, a PMU read and a debug comms channel read.
  if(KICKOS_ARCH STREQUAL "armv8a")
    list(APPEND KICKOS_EXPECT_FAULTS e0daif e0pmu e0dcc)
  endif()
endif()
# peer0, writing through window_memory_ro's read-only window and, killed, a reservation of
# main's in task_exit_cancelled_fault, and task_exit_member_fault's sibling, writing one too.
if(KICKOS_MEMORY_ENFORCED AND KICKOS_FAULT_ISOLATION)
  list(APPEND KICKOS_EXPECT_FAULTS peer0 txf)
endif()
# image_statics' peer, writing a static of main's image, on a region board.
if(KICKOS_MEMORY_ENFORCED AND KICKOS_FAULT_ISOLATION AND KICKOS_HAVE_MPU AND NOT KICKOS_HAVE_ASPACE
   AND NOT KICKOS_ARCH STREQUAL "sim")
  list(APPEND KICKOS_EXPECT_FAULTS peer0)
endif()
# parked_frame_ipsr's victim, whose return to thread mode through a stacked IPSR faults.
if(KICKOS_ARCH STREQUAL "armv7m" AND KICKOS_FAULT_ISOLATION)
  list(APPEND KICKOS_EXPECT_FAULTS peer0)
endif()
# task_exit_driver_trap's thread, trapping as a failing packaged driver thread does.
if(KICKOS_FAULT_ISOLATION)
  list(APPEND KICKOS_EXPECT_FAULTS txtrap)
endif()

# Comma-separated, never semicolons: ENVIRONMENT is itself a CMake list, so a raw list
# deref would split the value into further bogus environment entries.
list(REMOVE_DUPLICATES KICKOS_EXPECT_SKIPS)
list(REMOVE_DUPLICATES KICKOS_EXPECT_FAULTS)
set(_selftest_skips_list ${KICKOS_EXPECT_SKIPS})
set(_selftest_partials_list ${KICKOS_EXPECT_PARTIALS})
_selftest_names_known("the expected-skip set" ${_selftest_skips_list})
_selftest_names_known("the expected-partial set" ${_selftest_partials_list})
list(JOIN KICKOS_EXPECT_SKIPS "," KICKOS_EXPECT_SKIPS)
list(JOIN KICKOS_EXPECT_PARTIALS "," KICKOS_EXPECT_PARTIALS)
list(JOIN KICKOS_EXPECT_FAULTS "," KICKOS_EXPECT_FAULTS)
set(_selftest_env
  "EXPECT_SKIPS=${KICKOS_EXPECT_SKIPS}" "EXPECT_PARTIALS=${KICKOS_EXPECT_PARTIALS}"
  "EXPECT_FAULTS=${KICKOS_EXPECT_FAULTS}")

# The same expectations where a capture off silicon can read them: the bench runs
# tests/integration/check_tap_stream.sh with the arguments this file would have given it. The arm
# count comes off each image target and the three sets are the ones handed to the entries below.
# One row per image, `|` separated because the sets are comma-joined and any of them may be empty.
get_property(_selftest_manifest_images GLOBAL PROPERTY KICKOS_SELFTEST_IMAGES)
set(_selftest_manifest "")
foreach(_mf_img IN LISTS _selftest_manifest_images)
  get_target_property(_mf_arms ${_mf_img} KICKOS_TAP_ARMS)
  # get_target_property hands back `<var>-NOTFOUND` for a property never set, which is a
  # non-empty string: written out it would reach the capture as an arm count and be compared
  # against the plan as one.
  if(NOT _mf_arms MATCHES "^[0-9]+$")
    message(FATAL_ERROR
      "selftest: the image ${_mf_img} records no KICKOS_TAP_ARMS, so a capture of it could be "
      "checked against nothing. user/apps/common/selftest/CMakeLists.txt sets it per image.")
  endif()
  _selftest_image_sets(${_mf_img} "${_selftest_skips_list}" "${_selftest_partials_list}"
                      _mf_skips _mf_partials)
  get_target_property(_mf_left_out ${_mf_img} KICKOS_SELFTEST_LEFT_OUT)
  if(NOT _mf_left_out)
    set(_mf_left_out "")
  endif()
  string(APPEND _selftest_manifest "${_mf_img}|${_mf_arms}|${_mf_skips}|"
                                   "${_mf_partials}|${KICKOS_EXPECT_FAULTS}|${_mf_left_out}\n")
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/kickos-selftest-manifest.txt" "${_selftest_manifest}")

if(KICKOS_ARCH STREQUAL "sim")
  add_test(NAME selftest
    COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_sim_selftest.sh" "${_selftest_elf}"
            ${_selftest_arms})
  kickos_boot_timeout(selftest "${PROJECT_SOURCE_DIR}/tests/integration/check_sim_selftest.sh")
  set_property(TEST selftest APPEND PROPERTY ENVIRONMENT ${_selftest_env})

  # The sim's only coverage of the published console route.
  get_target_property(_simcon_arms selftest_simcon KICKOS_TAP_ARMS)
  _selftest_image_sets(selftest_simcon "${_selftest_skips_list}" "${_selftest_partials_list}"
                       _simcon_skips _simcon_partials)
  add_test(
    NAME    sim_published_console
    COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_sim_published.sh"
            "$<TARGET_FILE:selftest_simcon>" ${_simcon_arms})
  set_tests_properties(sim_published_console PROPERTIES TIMEOUT 60)
  set_property(TEST sim_published_console APPEND PROPERTY ENVIRONMENT
    "EXPECT_SKIPS=${_simcon_skips}" "EXPECT_PARTIALS=${_simcon_partials}"
    "EXPECT_FAULTS=${KICKOS_EXPECT_FAULTS}")

endif()

# Register each board's self-test image and expected arm count. A split board runs one image
# per part, each with its own gate.
get_property(_selftest_parts GLOBAL PROPERTY KICKOS_SELFTEST_PARTS)
if(_selftest_parts EQUAL 1)
  kickos_add_qemu_test(TARGET selftest
    SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_qemu_selftest.sh"
    ARGS ${_selftest_arms})
  if(TEST ${_tag}_selftest)
    set_property(TEST ${_tag}_selftest APPEND PROPERTY ENVIRONMENT ${_selftest_env})
    get_target_property(_left_out selftest KICKOS_SELFTEST_LEFT_OUT)
    if(_left_out)
      set_property(TEST ${_tag}_selftest APPEND PROPERTY ENVIRONMENT
        "SELFTEST_LEFT_OUT_FILE=${_left_out}")
    endif()
  endif()
endif()
# The same image entered at EL2 (hello.cmake's el2_entry is what says the machine enters there).
# What EL2 is programmed to varies with the interrupt controller and the core alone, so one
# posture of each carries it: GICv2, GICv3, and the later core.
if(KICKOS_CHIP STREQUAL "virt_arm64" AND TEST ${_tag}_selftest
   AND KICKOS_CONFIG_VARIANT MATCHES "^(base|gicv3|a710)$")
  kickos_qemu_machine("${KICKOS_BOARD}" _selftest_el2_env _selftest_el2_machine)
  kickos_add_qemu_test(NAME ${_tag}_el2_selftest TARGET selftest
    SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_qemu_selftest.sh"
    MACHINE "${_selftest_el2_machine},virtualization=on"
    ARGS ${_selftest_arms})
  set_property(TEST ${_tag}_el2_selftest APPEND PROPERTY ENVIRONMENT ${_selftest_env})
  get_target_property(_left_out selftest KICKOS_SELFTEST_LEFT_OUT)
  if(_left_out)
    set_property(TEST ${_tag}_el2_selftest APPEND PROPERTY ENVIRONMENT
      "SELFTEST_LEFT_OUT_FILE=${_left_out}")
  endif()
endif()
get_target_property(_selftest_rebased selftest KICKOS_REBASED_IMAGE_FILE)
if(_selftest_rebased AND TEST ${_tag}_selftest)
  kickos_qemu_machine("${KICKOS_BOARD}" _rb_env _rb_machine)
  add_test(NAME ${_tag}_selftest_rebased
    COMMAND "${CMAKE_COMMAND}" -E env ${_rb_env} QEMU_MACHINE=${_rb_machine} ${_selftest_env}
            "${PROJECT_SOURCE_DIR}/tests/integration/check_x86_64_rebased.sh"
            "${_selftest_rebased}" ${_selftest_arms})
  set_tests_properties(${_tag}_selftest_rebased PROPERTIES SKIP_RETURN_CODE 77)
  kickos_boot_timeout(${_tag}_selftest_rebased
    "${PROJECT_SOURCE_DIR}/tests/integration/check_x86_64_rebased.sh")
endif()
# Five-level paging, which the emulated processor offers and firmware leaves off: the image's
# kernel enters it before adopting the regime.
get_target_property(_selftest_la57 selftest KICKOS_LA57_IMAGE_FILE)
if(_selftest_la57 AND TEST ${_tag}_selftest)
  kickos_qemu_machine("${KICKOS_BOARD}" _la_env _la_machine)
  list(TRANSFORM _la_env APPEND ",+la57" REGEX "^KICKOS_X86_64_CPU=")
  if(NOT _la_env MATCHES "KICKOS_X86_64_CPU=[^;]*,[+]la57")
    message(FATAL_ERROR "KickOS: the board's emulator states no KICKOS_X86_64_CPU to add la57 to")
  endif()
  add_test(NAME ${_tag}_selftest_la57
    COMMAND "${CMAKE_COMMAND}" -E env ${_la_env} QEMU_MACHINE=${_la_machine}
            ${_selftest_env}
            "${PROJECT_SOURCE_DIR}/tests/integration/check_x86_64_la57.sh"
            "${_selftest_la57}" ${_selftest_arms})
  set_tests_properties(${_tag}_selftest_la57 PROPERTIES SKIP_RETURN_CODE 77)
  kickos_boot_timeout(${_tag}_selftest_la57
    "${PROJECT_SOURCE_DIR}/tests/integration/check_x86_64_la57.sh")
endif()

# An image the suite's gate above already boots is not registered twice.
get_property(_selftest_images GLOBAL PROPERTY KICKOS_SELFTEST_IMAGES)
if(_selftest_images)
  foreach(_img IN LISTS _selftest_images)
    if(TEST ${_tag}_${_img})
      continue()
    endif()
    get_target_property(_mb_arms ${_img} KICKOS_TAP_ARMS)
    _selftest_image_sets(${_img} "${_selftest_skips_list}" "${_selftest_partials_list}"
                         _mb_img_skips _mb_img_partials)
    kickos_add_qemu_test(TARGET ${_img}
      SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_qemu_selftest.sh"
      ARGS ${_mb_arms})
    if(NOT TEST ${_tag}_${_img})
      continue()
    endif()
    set_property(TEST ${_tag}_${_img} APPEND PROPERTY ENVIRONMENT
      "EXPECT_SKIPS=${_mb_img_skips}"
      "EXPECT_PARTIALS=${_mb_img_partials}"
      "EXPECT_FAULTS=${KICKOS_EXPECT_FAULTS}")
    get_target_property(_left_out ${_img} KICKOS_SELFTEST_LEFT_OUT)
    if(_left_out)
      set_property(TEST ${_tag}_${_img} APPEND PROPERTY ENVIRONMENT
        "SELFTEST_LEFT_OUT_FILE=${_left_out}")
    endif()
  endforeach()
endif()

# The out-of-tree package gate, on ONE BOARD PER KICKOS_ARCH. Registered on two of the
# seventy-one presets it leaves every arch-private installed header unexamined.
#
# The map is data (tests/integration/oot_arch_boards.txt). Every configure holds its own arch's
# row, and CI configures every arch, so a new arch cannot quietly get no row.
set(_oot_map "${PROJECT_SOURCE_DIR}/tests/integration/oot_arch_boards.txt")
# The rows match a literal space, never [ \t]: CMake's regex engine has no tab escape, so the
# class would silently reduce to "space or the letter t". A tab is refused outright instead.
file(READ "${_oot_map}" _oot_text)
string(FIND "${_oot_text}" "\t" _oot_tab)
if(NOT _oot_tab EQUAL -1)
  message(FATAL_ERROR "${_oot_map} holds a tab; its columns are separated by spaces")
endif()
file(STRINGS "${_oot_map}" _oot_rows REGEX "^[^#]")
file(GLOB _oot_descs "${PROJECT_SOURCE_DIR}/boards/*/board.cmake")
set(_oot_arches "")
foreach(_oot_desc IN LISTS _oot_descs)
  file(STRINGS "${_oot_desc}" _oot_states REGEX "^set\\(KICKOS_ARCH +\"[A-Za-z0-9_]+\"\\)")
  string(REGEX REPLACE "^set\\(KICKOS_ARCH +\"([A-Za-z0-9_]+)\"\\)$" "\\1" _oot_states
         "${_oot_states}")
  list(APPEND _oot_arches ${_oot_states})
endforeach()
set(_oot_board "")
set(_oot_own 0)
foreach(_oot_row IN LISTS _oot_rows)
  if(NOT _oot_row MATCHES "^(covers +[A-Za-z0-9_]+ +[A-Za-z0-9_-]+|declines +[A-Za-z0-9_]+ +[^ ].*)$")
    message(FATAL_ERROR "${_oot_map}: '${_oot_row}' is neither `covers <arch> <board>` nor "
                        "`declines <arch> <reason>`")
  endif()
  string(REGEX MATCH "^([a-z]+) +([A-Za-z0-9_]+) +(.*)$" _oot_m "${_oot_row}")
  if(NOT CMAKE_MATCH_2 IN_LIST _oot_arches)
    message(FATAL_ERROR "${_oot_map}: '${_oot_row}' names an arch no boards/*/board.cmake states, "
                        "so no configure ever reads it")
  endif()
  if(CMAKE_MATCH_2 STREQUAL KICKOS_ARCH)
    math(EXPR _oot_own "${_oot_own} + 1")
    if(CMAKE_MATCH_1 STREQUAL "covers")
      set(_oot_board "${CMAKE_MATCH_3}")
    endif()
  endif()
endforeach()
if(NOT _oot_own EQUAL 1)
  message(FATAL_ERROR "${_oot_map} holds ${_oot_own} rows for ${KICKOS_ARCH}, and every arch a "
                      "board states needs exactly one: covers, with the board whose preset runs "
                      "the out-of-tree package gate, or declines, with the reason no package can "
                      "be consumed on it yet")
endif()
if(_oot_board)
  set(_oot_desc "${PROJECT_SOURCE_DIR}/boards/${_oot_board}/board.cmake")
  if(NOT EXISTS "${_oot_desc}")
    message(FATAL_ERROR "${_oot_map} covers ${KICKOS_ARCH} with board ${_oot_board}, which has no "
                        "${_oot_desc}")
  endif()
  file(STRINGS "${_oot_desc}" _oot_states REGEX "^set\\(KICKOS_ARCH +\"${KICKOS_ARCH}\"\\)")
  if(_oot_states STREQUAL "")
    message(FATAL_ERROR "${_oot_map} covers ${KICKOS_ARCH} with board ${_oot_board}, whose "
                        "${_oot_desc} states another arch")
  endif()
  file(GLOB _oot_presets "${PROJECT_SOURCE_DIR}/CMakePresets.json"
                         "${PROJECT_SOURCE_DIR}/cmake/presets/*.json")
  set(_oot_sets "")
  foreach(_oot_preset IN LISTS _oot_presets)
    file(STRINGS "${_oot_preset}" _oot_set REGEX "\"KICKOS_BOARD\": *\"${_oot_board}\"")
    list(APPEND _oot_sets ${_oot_set})
  endforeach()
  if(NOT _oot_sets)
    message(FATAL_ERROR "${_oot_map} covers ${KICKOS_ARCH} with board ${_oot_board}, which no "
                        "configure preset sets as KICKOS_BOARD, so the gate runs on none")
  endif()
endif()

if(_oot_board AND KICKOS_BOARD STREQUAL _oot_board)
  # FIXTURES_REQUIRED is named explicitly: without it ctest -j runs cmake --install on the
  # build dir concurrently with kickos_build and fails about one run in ten.
  if(KICKOS_ARCH STREQUAL "sim")
    add_test(
      NAME    oot_export
      COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_oot_export.sh"
              "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}"
              "${CMAKE_COMMAND}" "${CMAKE_GENERATOR}")
    kickos_host_gate(oot_export TIMEOUT 420)
    set_tests_properties(oot_export PROPERTIES FIXTURES_REQUIRED kickos_build)
  else()
    # The HOST readelf, not this board's: it reads every machine the fleet targets, and the
    # xtensa and rx toolchains ship none for CMAKE_READELF to find.
    add_test(
      NAME    oot_export_mcu
      COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_oot_export_mcu.sh"
              "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}"
              "${CMAKE_COMMAND}" "${CMAKE_GENERATOR}")
    kickos_host_gate(oot_export_mcu TIMEOUT 300)
    set_tests_properties(oot_export_mcu PROPERTIES FIXTURES_REQUIRED kickos_build)
    kickos_qemu_machine("${KICKOS_BOARD}" _oot_qemu_env _oot_qemu_machine)
    if(NOT _oot_qemu_machine STREQUAL "")
      add_test(
        NAME    ${_tag}_oot_mcu_app
        COMMAND "${CMAKE_COMMAND}" -E env ${_oot_qemu_env} QEMU_MACHINE=${_oot_qemu_machine}
                "${PROJECT_SOURCE_DIR}/tests/integration/check_oot_mcu_run.sh"
                "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}" "${CMAKE_COMMAND}")
      set_tests_properties(${_tag}_oot_mcu_app PROPERTIES SKIP_RETURN_CODE 77
                                                          FIXTURES_REQUIRED kickos_build)
      kickos_boot_timeout(${_tag}_oot_mcu_app
        "${PROJECT_SOURCE_DIR}/tests/integration/check_oot_mcu_run.sh" WORK 300)
      # Two systems of different pool sizes over the package's one set of kernel archives.
      add_test(
        NAME    ${_tag}_pool_abi_two
        COMMAND "${CMAKE_COMMAND}" -E env ${_oot_qemu_env} QEMU_MACHINE=${_oot_qemu_machine}
                "${PROJECT_SOURCE_DIR}/tests/integration/check_pool_abi.sh"
                "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}" "${CMAKE_COMMAND}" two)
      set_tests_properties(${_tag}_pool_abi_two PROPERTIES SKIP_RETURN_CODE 77
                                                           FIXTURES_REQUIRED kickos_build)
      kickos_boot_timeout(${_tag}_pool_abi_two
        "${PROJECT_SOURCE_DIR}/tests/integration/check_pool_abi.sh" BOOTS 2 WORK 400)
    endif()
    add_test(
      NAME    ${_tag}_pool_abi_skew
      COMMAND "${PROJECT_SOURCE_DIR}/tests/integration/check_pool_abi.sh"
              "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}" "${CMAKE_COMMAND}" skew)
    kickos_host_gate(${_tag}_pool_abi_skew TIMEOUT 400)
    set_tests_properties(${_tag}_pool_abi_skew PROPERTIES FIXTURES_REQUIRED kickos_build)
  endif()
endif()

# Every archive of the rescan group, so the gate sees the WHOLE set of definitions the link had
# to choose from; a partial list reads a backend as absent. add_test does NOT split a
# $<TARGET_OBJECTS:> expansion, so they arrive as one semicolon-joined argument.
set(_seam_archives "$<TARGET_FILE:kickos_kernel>" "$<TARGET_FILE:kickos_lib>"
                   "$<TARGET_FILE:kickos_user_${KICKOS_LIBC_DEFAULT}>"
                   "$<TARGET_FILE:kickos_arch_${KICKOS_ARCH}>")
if(KICKOS_CHIP AND TARGET kickos_chip_${KICKOS_CHIP})
  list(APPEND _seam_archives "$<TARGET_FILE:kickos_chip_${KICKOS_CHIP}>")
endif()
# The CLASS BACKEND this image actually linked, which is outside the rescan group by
# construction (it must precede it) and so is in none of the lists above. Without it the
# shadowing legs below cannot see the very definition they exist to protect, and a second
# definer of a class symbol passes the gate green. Read off the app target rather than off the
# selection, so an image that declares no class adds nothing and the gate does not inventory a
# definition this link never had to choose from.
get_target_property(_class_backends selftest KICKOS_APP_CLASS_BACKENDS)
if(_class_backends)
  foreach(_cb ${_class_backends})
    list(APPEND _seam_archives "$<TARGET_FILE:${_cb}>")
  endforeach()
endif()
if(TARGET kickos_string)
  list(APPEND _seam_archives "$<TARGET_OBJECTS:kickos_string>")
endif()
list(APPEND _seam_archives "$<TARGET_OBJECTS:selftest>")
get_target_property(_selftest_core selftest KICKOS_SELFTEST_CORE)
if(_selftest_core)
  list(APPEND _seam_archives "$<TARGET_OBJECTS:${_selftest_core}>")
endif()
add_test(
  NAME    seam_defaults
  COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_seam_defaults.sh"
          "${CMAKE_NM}" "${CMAKE_READELF}"
          "${_selftest_elf}" "${_selftest_map}"
          "${PROJECT_SOURCE_DIR}/tests/static/weak_allowlist.txt"
          ${_seam_archives})
kickos_host_gate(seam_defaults)

# Driver-class shadowing gate, on the SAME inventory.
add_test(
  NAME    class_backend
  COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_class_backend.sh"
          "${CMAKE_NM}"
          # Escaped, because CMake splits an unescaped `;` in a COMMAND argument into
          # separate arguments and the positional ones after it would shift.
          "${PROJECT_SOURCE_DIR}/user/include/kickos/driver\;${PROJECT_SOURCE_DIR}/user/include/kickos\;${PROJECT_SOURCE_DIR}/user/include/kickos/sys"
          "${_selftest_map}"
          ${_seam_archives})
kickos_host_gate(class_backend)

# The rv64 reader below takes THREE images, so a reference the optimiser only emits in one of
# them is still in the corpus. A shape preset that builds no cxxtest leaves it to the reference.
if(KICKOS_HAVE_ASPACE AND KICKOS_ARCH STREQUAL "rv64imac" AND TARGET cxxtest)
  # The app window is at 0x40000000, inside medlow's absolute reach, so ld rewrites a kernel
  # reference to it into lui+addi and the link succeeds, relaxation or not. This reads the
  # kernel archives' relocations, which name the symbol an instruction operand resolves to
  # whatever the linker did to the encoding.
  add_test(
    NAME    riscv_kernel_apphalf
    COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_riscv_kernel_apphalf.sh"
            "${CMAKE_READELF}"
            "${PROJECT_SOURCE_DIR}/tests/static/riscv_apphalf_allowlist.txt"
            # With each program its link embeds, whose symbols are its ELF's alone.
            "$<TARGET_FILE:selftest>"
            "$<TARGET_FILE:hello>"
            "$<TARGET_FILE:cxxtest>"
            "--"
            "$<TARGET_FILE:kickos_kernel>"
            "$<TARGET_FILE:kickos_arch_${KICKOS_ARCH}>"
            "$<TARGET_FILE:kickos_chip_${KICKOS_CHIP}>")
  kickos_host_gate(riscv_kernel_apphalf)
  # Three images, so a reference the optimiser emits in one alone is still read.
  foreach(_img IN ITEMS hello selftest cxxtest)
    kickos_image_rule(rv64_wx ${_img})
    kickos_image_rule(rv64_gp ${_img})
  endforeach()
endif()
if(KICKOS_HAVE_MPU AND KICKOS_ARCH STREQUAL "armv7m")
  kickos_image_rule(ctor selftest)
endif()

# App-window leak guard for the inverted .appdata scheme: the enforcing linker scripts name the
# CLOSED privileged set and the app sections catch everything else, so ONE renamed selector drops
# a whole archive into a window domain.cc grants to every unprivileged thread, with the script's
# own ASSERT(_ebss > _sbss) still true.
#
# The window bounds and the privileged set both differ by board shape, so both are arguments.
# MPU boards carve one writable window and select kernel/arch/chip/lib kernel-side. Each image
# links its own lib and none of the other three.
if(KICKOS_HAVE_MPU AND NOT KICKOS_ARCH STREQUAL "sim")
  set(_appdata_image_archives
      "--"
      "$<TARGET_FILE:kickos_kernel>"
      "$<TARGET_FILE:kickos_arch_${KICKOS_ARCH}>"
      "$<TARGET_FILE:kickos_chip_${KICKOS_CHIP}>")
  add_test(
    NAME    appdata_no_kernel
    COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_appdata_no_kernel.sh"
            "${CMAKE_NM}"
            "$<TARGET_FILE:selftest>"
            "${_selftest_map}"
            "__kickos_appdata_start:__kickos_appdata_end"
            "--"
            "$<TARGET_FILE:kickos_kernel>"
            "$<TARGET_FILE:kickos_arch_${KICKOS_ARCH}>"
            "$<TARGET_FILE:kickos_chip_${KICKOS_CHIP}>"
            "$<TARGET_FILE:kickos_lib>"
            ${_appdata_image_archives})
  kickos_host_gate(appdata_no_kernel TIMEOUT 60)
endif()

# Split-image boards separate writable app data and user executable code.
# Keep kernel, arch, and chip archives outside both; libkickos_lib is app code.
# On x86_64 the boot and landing objects are the kernel's too, linked as objects rather than
# archived.
if(KICKOS_HAVE_ASPACE)
  set(_appdata_image "$<TARGET_FILE:selftest>")
  set(_appdata_map "${_selftest_map}")
  set(_appdata_windows "__kickos_app_sram_start:__kickos_app_sram_end"
                       "__kickos_app_rom_start:__kickos_app_rom_end")
  set(_appdata_kernel_objects "")
  if(KICKOS_ARCH STREQUAL "x86_64")
    # The PE32+ image holds the programs at an address firmware chooses, every byte of which a
    # space maps.
    set(_appdata_windows "__kickos_image0_load_start:__kickos_images_load_end")
    set(_appdata_kernel_objects $<TARGET_OBJECTS:kickos_x86_64_landed_kernel>)
    if(KICKOS_KERNEL_CORES GREATER 1)
      list(APPEND _appdata_kernel_objects $<TARGET_OBJECTS:kickos_x86_64_boot_ap>)
    else()
      list(APPEND _appdata_kernel_objects $<TARGET_OBJECTS:kickos_x86_64_boot>)
    endif()
  endif()
  # A program the kernel's link embeds links none of the kernel's archives either.
  set(_appdata_program_archives "")
  if(KICKOS_IMAGE_EMBED)
    set(_appdata_program_archives
        "--"
        "$<TARGET_FILE:kickos_kernel>"
        "$<TARGET_FILE:kickos_arch_${KICKOS_ARCH}>"
        "$<TARGET_FILE:kickos_chip_${KICKOS_CHIP}>")
  endif()
  add_test(
    NAME    appdata_no_kernel
    COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_appdata_no_kernel.sh"
            "${CMAKE_NM}"
            "${_appdata_image}"
            "${_appdata_map}"
            ${_appdata_windows}
            "--"
            "$<TARGET_FILE:kickos_kernel>"
            "$<TARGET_FILE:kickos_arch_${KICKOS_ARCH}>"
            "$<TARGET_FILE:kickos_chip_${KICKOS_CHIP}>"
            ${_appdata_kernel_objects}
            ${_appdata_program_archives}
    COMMAND_EXPAND_LISTS)
  kickos_host_gate(appdata_no_kernel TIMEOUT 60)
endif()
