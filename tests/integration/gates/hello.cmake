# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The gates riding `hello`. Most of them are not about hello: it is the smallest image that
# boots a chip, so a gate needing any linked image of this board takes this one. Each such
# gate says what it reads and out of what.

if(NOT TARGET hello)
  return()
endif()
kickos_app_judge(hello tests/integration/check_qemu_hello.sh)

set(_hello_qemu "${PROJECT_SOURCE_DIR}/tests/integration/check_qemu_hello.sh")

if(KICKOS_ARCH STREQUAL "sim")
  add_test(
    NAME    hello_demo
    COMMAND "${CMAKE_COMMAND}" -E env
            "${PROJECT_SOURCE_DIR}/tests/integration/check_hello.py"
            "$<TARGET_FILE:hello>")
  # Above check_hello.py's own waits, 10 s for the exchanges and 5 s for the exit.
  set_tests_properties(hello_demo PROPERTIES TIMEOUT 20)
  if(TARGET hello_c)
    add_test(
      NAME    hello_c_demo
      COMMAND "${CMAKE_COMMAND}" -E env
              "${PROJECT_SOURCE_DIR}/tests/integration/check_hello.py"
              "$<TARGET_FILE:hello_c>")
    set_tests_properties(hello_c_demo PROPERTIES TIMEOUT 20)
  endif()
endif()

# Every board with an emulator boots these images through the same script and reports under the
# derived <board tag>_hello and <board tag>_hello_c names.
kickos_add_qemu_test(TARGET hello SCRIPT "${_hello_qemu}")
if(TARGET hello_c)
  kickos_add_qemu_test(TARGET hello_c SCRIPT "${_hello_qemu}")
endif()

# Copies of the image with a damaged program header, which the link's check and the boot refuse.
kickos_add_qemu_test(NAME ${_tag}_damaged_image TARGET hello
  SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_damaged_image.sh"
  ARGS "${CMAKE_NM}" "${PROJECT_SOURCE_DIR}/tools"
  BOOTS 3)

# The same image on the machine that hands every core over at EL2; the kernel drops to EL1 on
# each. Under one image per node this image boots one node alone: ampping.cmake carries the
# partition claim.
if(KICKOS_CHIP STREQUAL "virt_arm64" AND NOT KICKOS_AMP_OWN_IMAGE)
  kickos_qemu_machine("${KICKOS_BOARD}" _hello_el2_env _hello_el2_machine _hello_el2_cpus)
  kickos_add_qemu_test(NAME ${_tag}_el2_entry TARGET hello
    SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_arm64_el2.sh"
    MACHINE "${_hello_el2_machine},virtualization=on"
    ARGS ${_hello_el2_cpus})
endif()

# tools/gdb/kickos.py against the emulator's gdb stub: a stop in the root task loads image 0's
# program ELF, which is where its symbols are on a board whose images the kernel's link embeds.
if(KICKOS_IMAGE_EMBED)
  find_program(KICKOS_GDB NAMES gdb-multiarch)
  set(_hello_gdb gdb-multiarch)
  if(KICKOS_GDB)
    set(_hello_gdb "${KICKOS_GDB}")
  endif()
  kickos_add_qemu_test(NAME ${_tag}_gdb_space TARGET hello
    SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_gdb_space.sh"
    ARGS "${_hello_gdb}" "${CMAKE_NM}" "${PROJECT_SOURCE_DIR}"
    BOOTS 2)
endif()

# The secondary-arrival gate, on the smallest image that boots the chip: every core comes up
# in arch_init, so the app itself is only what carries the release there. The expected count is
# the configured one, and the script boots the image a second time on a machine one core short.
#
# Both backends bind the short-machine arm to the count, by different mechanisms: arm64 has
# firmware that refuses a start, and rv64 has none, so there the missing hart never publishes
# arrival and the bounded wait names it.
#
# Not x86_64, for this gate or the doorbell one below: q35 prints no `# smp:` banner, and QEMU's
# x86 model names no core in an interrupt event, so a second channel would have to read the
# execution log. The image holds both claims there: the selftest's `# smp sched` line counts the
# cores in the scheduler, and the boot's fatal doorbell self-check answers for every core.
if(KICKOS_NUM_CORES GREATER 1 AND KICKOS_ARCH MATCHES "^(armv8a|rv64imac)$")
  kickos_add_qemu_test(NAME ${_tag}_smp_arrival TARGET hello
    SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_smp_arrival.sh"
    ARGS ${KICKOS_NUM_CORES} "pong 3" ${KICKOS_ARCH}
    BOOTS 2)
endif()

# The doorbell-and-lock gate, on a witness tree's build of the same image: the round runs in
# arch_init of a KICKOS_WITNESS_DOORBELL kernel, so the app is only what carries it there. It
# reads QEMU's own GIC trace beside the console, which is why it needs no app of its own and why
# its verdict does not rest on a number the image printed.
#
# The rv64 arm has one channel rather than two and its header says so: the CLINT store that
# raises a doorbell carries no trace event, so no arm there counts raises. What the trap log
# does carry is the hart and the cause, which is what the per-peer and initiator arms read.
# It is keyed on the kernel-core count where arm64 is keyed on the machine's.
set(_hello_doorbell FALSE)
if(KICKOS_ARCH STREQUAL "armv8a" AND KICKOS_NUM_CORES GREATER 1)
  set(_hello_doorbell TRUE)
elseif(KICKOS_ARCH STREQUAL "rv64imac" AND KICKOS_KERNEL_CORES GREATER 1)
  set(_hello_doorbell TRUE)
endif()
if(_hello_doorbell)
  kickos_add_qemu_test(NAME ${_tag}_smp_doorbell TARGET hello
    SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_smp_doorbell.sh"
    ARGS ${KICKOS_NUM_CORES} "pong 3" ${KICKOS_ARCH} "${PROJECT_SOURCE_DIR}" "${CMAKE_COMMAND}"
         "${_fs_preset_key}" "${PROJECT_BINARY_DIR}" "${PROJECT_BINARY_DIR}/doorbell-witness"
    WORK 300)
  # Serial: the emulator arm reads whether a core took the doorbell interrupt, and a core that
  # is already spinning in the lock's acquire loop answers by polling instead and acknowledges
  # nothing. Which path runs depends on host scheduling, the guest clock tracking host time, so
  # peers competing for CPU turn a correct image red.
  set_tests_properties(${_tag}_smp_doorbell PROPERTIES RUN_SERIAL TRUE)
endif()

# Orders and words of the linked image no build rule can see (tests/static/check_image_rules.sh).
if(KICKOS_ARCH STREQUAL "armv8a")
  kickos_image_rule(arm64_entry hello)
elseif(KICKOS_ARCH STREQUAL "rv32imac")
  kickos_image_rule(rv32_trap hello "$<TARGET_FILE:kickos_arch_${KICKOS_ARCH}>"
                    "${KICKOS_CHIP_LIMITS_H}")
endif()
if(KICKOS_CHIP STREQUAL "esp32c6" AND KICKOS_AMP_OWN_IMAGE AND KICKOS_AMP_NODE_ID EQUAL 0)
  kickos_image_rule(c6_lp_stub hello)
endif()
# The esp32c6 HP core is entered from the ROM loader, whose own stores are its own to fence.
if(KICKOS_CHIP MATCHES "^virt_rv(32|64)$")
  kickos_image_rule(rv_entry hello)
endif()
if(KICKOS_NUM_CORES EQUAL 1)
  kickos_image_rule(cpu_id hello)
endif()
# hello prints through kos::print and allocates nowhere. The sim's allocator is the host's.
if(NOT KICKOS_ARCH STREQUAL "sim")
  kickos_image_rule(no_alloc hello)
endif()
# The kernel's own view of the window every AMP node writes, whole. MAIR_EL1 slot 2 is Normal
# non-cacheable, slot 0 write-back (arch/arm64/common/vmsa.h).
if(KICKOS_AMP_NODE AND KICKOS_AMP_OWN_IMAGE)
  math(EXPR _hello_window "${KICKOS_AMP_PARTITION_BASE} + ${KICKOS_AMP_SLICES_SIZE}")
endif()
if(KICKOS_CHIP STREQUAL "virt_arm64" AND KICKOS_AMP_OWN_IMAGE)
  set(_hello_window_slot 0)
  if(KICKOS_AMP_WINDOW_UNCACHED)
    set(_hello_window_slot 2)
  endif()
  kickos_image_rule(arm64_window hello ${_hello_window} ${KICKOS_AMP_SHARED_SIZE} ${_hello_window_slot})
endif()

# This emulated machine's entries carry no memory type.
if(KICKOS_ARCH STREQUAL "rv64imac" AND KICKOS_AMP_OWN_IMAGE)
  math(EXPR _hello_slice "${KICKOS_AMP_PARTITION_BASE} + ${KICKOS_AMP_IMAGE_OFFSET}")
  kickos_image_rule(rv64_node_map hello ${_hello_slice} ${KICKOS_AMP_IMAGE_SIZE} 000
                    ${_hello_window} ${KICKOS_AMP_SHARED_SIZE} 000)
endif()
# The CV1800B's do. Its two cores make no partition of any board yet, so its own startup.S is assembled
# for one, with the window's type derived from its chip file as a board's is.
if(KICKOS_CHIP STREQUAL "cv1800b" AND NOT KICKOS_AMP_NODE)
  include(amp_share)
  kickos_amp_window_type(_pair_uncached CORES 0 1 COHERENT "${KICKOS_CHIP_COHERENT_CORES}" FORCED OFF
                         OWN_IMAGE 1 TRANSLATES "${KICKOS_HAVE_ASPACE}"
                         MEMORY_TYPE "${KICKOS_CHIP_MEMORY_TYPE}" CHIP "${KICKOS_CHIP}"
                         ORIGIN "tests/integration/amp_window/cv1800b_pair.S")
  add_library(amp_window_cv1800b OBJECT "${PROJECT_SOURCE_DIR}/tests/integration/amp_window/cv1800b_pair.S")
  target_include_directories(amp_window_cv1800b PRIVATE
    $<TARGET_PROPERTY:kickos_chip_cv1800b,INCLUDE_DIRECTORIES>
    "${PROJECT_SOURCE_DIR}/arch/riscv/chip/cv1800b")
  target_compile_definitions(amp_window_cv1800b PRIVATE
    $<TARGET_PROPERTY:kickos_chip_cv1800b,COMPILE_DEFINITIONS> PAIR_WINDOW_UNCACHED=${_pair_uncached})
  target_compile_options(amp_window_cv1800b PRIVATE $<TARGET_PROPERTY:kickos_chip_cv1800b,COMPILE_OPTIONS>)
  # 600 is cacheable and bufferable, 200 bufferable alone (boot_layout.ld.h).
  add_test(NAME image_rv64_node_map_cv1800b
    COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_image_rules.sh" rv64_node_map "${CMAKE_OBJDUMP}"
            "$<TARGET_OBJECTS:amp_window_cv1800b>" 0x82000000 0x1E00000 600 0x83E00000 0x200000 200)
  kickos_host_gate(image_rv64_node_map_cv1800b)
endif()

# The memory barriers no run can miss (tests/static/check_image_rules.sh, rule barrier), each where
# the image carries the function that owes it: --gc-sections drops one nothing calls.
#   arch_ipi_fence    called by the AMP window and by the GICv3 send, so not by a GICv2 or rv64
#                     image of one kernel. An M-profile DMB has one defined option, SY.
#   the sends         ahead of the write that rings the peer; on x86_64 MFENCE, then LFENCE.
#   rv64 lines        above one kernel core a raise is posted to the line's hart.
#   rv64 lock         taken by a load and a fence, given back by a fence and a store.
#   rv64 harts        the trap and the parked hart drop the ring before they read what it announces.
#   the ARM64 ring    acknowledged or cleared, and that seen by the controller, ahead of the same read.
#   service_fence     armv8a alone: on rv64 its SFENCE.VMA orders later fetches too.
#   the TLB flushes   armv8a above one kernel core: the broadcast forms, no run seeing a local one
#                     where the host suite (tests/unit/mapexec) stops at the wrapper's call.
set(_barriers "")
if(KICKOS_ARCH STREQUAL "armv8a" AND KICKOS_NUM_CORES GREATER 1)
  list(APPEND _barriers "_ZN6kickos8doorbell13service_fenceENS0_8ObservedE=^isb$")
endif()
if(KICKOS_ARCH STREQUAL "armv8a" AND (KICKOS_AMP_NODE OR KICKOS_NUM_CORES GREATER 1))
  list(APPEND _barriers "kickos_armv8a_gic_dispatch=^dsb sy$=^bl .*<kickos_doorbell_service>$")
endif()
if(KICKOS_ARCH STREQUAL "armv8a" AND KICKOS_KERNEL_CORES GREATER 1)
  list(APPEND _barriers "kickos_armv8a_gic_doorbell_clear=^dsb sy$")
  list(APPEND _barriers "arch_aspace_destroy=^tlbi vmalle1is$"
       "_ZN12_GLOBAL__N_1L18invalidate_page_ifEmb=^tlbi vaae1is,")
endif()
if(KICKOS_ARCH STREQUAL "armv8a" AND KICKOS_ARM64_GIC_VERSION EQUAL 3
   AND (KICKOS_AMP_NODE OR KICKOS_NUM_CORES GREATER 1))
  # The full system where the window is uncached: a node may be outside this cluster's domains.
  set(_domain ish)
  if(KICKOS_AMP_WINDOW_UNCACHED)
    set(_domain sy)
  endif()
  list(APPEND _barriers "arch_ipi_fence=^dmb ${_domain}$"
       "kickos_armv8a_gic_doorbell_send=^dsb ${_domain}$=^msr icc_sgi1r_el1,")
elseif(KICKOS_ARCH MATCHES "^rv(32|64)imac$" AND KICKOS_AMP_NODE)
  # objdump's word for `fence iorw, iorw`: over memory alone, the store that opens this node's
  # doorbell could reach the controller after the load of the rings, and a ring between them is lost.
  list(APPEND _barriers "arch_ipi_fence=^fence$")
elseif(KICKOS_ARCH STREQUAL "armv7m" AND KICKOS_AMP_NODE)
  list(APPEND _barriers "arch_ipi_fence=^dmb sy$")
elseif(KICKOS_ARCH STREQUAL "x86_64" AND KICKOS_KERNEL_CORES GREATER 1)
  list(APPEND _barriers "_ZN6kickos6x86_6418apic_doorbell_sendEj=^mfence$=^lfence$"
       "_ZN6kickos6x86_6418apic_doorbell_sendEj=^lfence$=^wrmsr$")
endif()
if(KICKOS_ARCH STREQUAL "rv64imac")
  if(KICKOS_KERNEL_CORES GREATER 1)
    list(APPEND _barriers "arch_irq_inject=^fence rw,rw$" "kickos_rv64_isr_dispatch=^fence rw,rw$"
         "arch_irq_clear_pending=^fence rw,rw$" "arch_kernel_lock=^fence r,rw$"
         "arch_kernel_unlock=^fence rw,w$")
  endif()
  if(KICKOS_NUM_CORES GREATER 1 OR KICKOS_AMP_NODE)
    list(APPEND _barriers "kickos_rv64_mtrap=^fence o,r$=^csrs mip,")
  endif()
  # Node 0 of an AMP partition holds the park of every hart.
  if(KICKOS_NUM_CORES GREATER 1 OR (KICKOS_AMP_NODE AND KICKOS_AMP_NODE_ID EQUAL 0))
    list(APPEND _barriers "_start=^fence o,r$=^ld t0,0[(]s10[)]$" "_start=^fence r,rw$")
  endif()
endif()
if(_barriers)
  kickos_image_rule(barrier hello ${_barriers})
endif()

# tools/uboot-load.py against the machine-mode U-Boot of Debian's u-boot-qemu.
if(KICKOS_ARCH STREQUAL "rv64imac" AND KICKOS_CONFIG_VARIANT STREQUAL "base")
  foreach(_transport serial tftp)
    kickos_add_qemu_test(NAME rv64_uboot_load_${_transport} TARGET hello BOUND 60
                         SCRIPT "${PROJECT_SOURCE_DIR}/tests/integration/check_uboot_load.py"
                         ARGS ${_transport})
  endforeach()
endif()
