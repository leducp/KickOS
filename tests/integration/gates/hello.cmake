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

# The TLB maintenance the map editor spends, read out of the linked image. Registered from both
# arm64 postures because the shareability it requires differs between them and the gate is handed
# the core count; it runs no image, so it carries the host label.
if(KICKOS_ARCH STREQUAL "armv8a")
  add_test(NAME tlbi_shareability
    COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_tlbi_shareability.sh"
            "$<TARGET_FILE:hello>" "${KICKOS_KERNEL_CORES}" "${CMAKE_NM}" "${CMAKE_OBJDUMP}")
  kickos_host_gate(tlbi_shareability)
endif()

# The doorbell service's instruction barrier, read out of the linked image. Keyed on the core
# count, not the kernel-core count: the service is compiled whenever the image drives more than one
# core, so it exists under AMP, where one kernel schedules one core.
# It runs no image, so it carries the host label.
#
# armv8a only: on rv64imac the service's SFENCE.VMA also orders later instruction fetches.
if(KICKOS_ARCH STREQUAL "armv8a" AND KICKOS_NUM_CORES GREATER 1)
  add_test(NAME doorbell_isb
    COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_doorbell_isb.sh"
            "$<TARGET_FILE:hello>" "${CMAKE_NM}" "${CMAKE_OBJDUMP}")
  kickos_host_gate(doorbell_isb)
endif()

# Orders and words of the linked image no build rule can see (tests/static/check_image_rules.sh).
if(KICKOS_ARCH STREQUAL "armv8a")
  kickos_image_rule(arm64_entry hello)
elseif(KICKOS_ARCH STREQUAL "rv32imac")
  kickos_image_rule(rv32_trap hello "$<TARGET_FILE:kickos_arch_${KICKOS_ARCH}>"
                    "${KICKOS_CHIP_LIMITS_H}")
endif()
if(KICKOS_CHIP STREQUAL "esp32c6" AND NOT (KICKOS_AMP_OWN_IMAGE AND KICKOS_AMP_NODE_ID EQUAL 1))
  kickos_image_rule(c6_hp hello)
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
# The kernel's own view of an AMP user share: MAIR_EL1 slot 2 is Normal non-cacheable, slot 0
# write-back (arch/arm64/common/vmsa.h).
set(_hello_share_size 0)
if(KICKOS_CHIP STREQUAL "virt_arm64" AND KICKOS_AMP_OWN_IMAGE
   AND NOT "${KICKOS_AMP_USER_SHARE_SIZE}" STREQUAL "")
  math(EXPR _hello_share_size "${KICKOS_AMP_USER_SHARE_SIZE}")
endif()
if(_hello_share_size GREATER 0)
  math(EXPR _hello_share_base "${KICKOS_AMP_PARTITION_BASE} + ${KICKOS_AMP_SLICES_SIZE} + ${KICKOS_AMP_SHARED_SIZE} - ${_hello_share_size}")
  set(_hello_share_slot 0)
  if(KICKOS_AMP_USER_SHARE_UNCACHED)
    set(_hello_share_slot 2)
  endif()
  kickos_image_rule(arm64_share hello ${_hello_share_base} ${_hello_share_size} ${_hello_share_slot})
endif()

# The per-core ATOMCTL seat with its read-back, and the interrupt posture the secondary park
# holds across its sleep decision, read out of the linked image. The seat on every LX6 image:
# ATOMCTL governs every S32C1I the image can execute, and a single-core build reaches the
# register on the same boot path. The park only where the image drives more than one core,
# the one place it is compiled.
# It runs no image, so it carries the host label.
if(KICKOS_ARCH STREQUAL "lx6")
  add_test(NAME lx6_park_mask
    COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_lx6_park_mask.sh"
            "$<TARGET_FILE:hello>" "${CMAKE_NM}" "${CMAKE_OBJDUMP}" ${KICKOS_NUM_CORES})
  kickos_host_gate(lx6_park_mask)
endif()

# arch_ipi_fence's own barrier, read out of the linked image. It is reached through a plain call
# from amp::window_init and from the deferred-seat scan in the raise path, and no callgraph gate
# follows either, so nothing else in the tree would notice the body being emptied.
#
# Keyed on where a caller exists, and not on the core count: the deferred-seat pairing lives in
# the GICv3 backend and in the AMP window, so a GICv2 SMP image links no caller and
# --gc-sections drops the symbol entirely. imx8mp-evk is the other half of the same key, being
# GICv3 at one core and no AMP node, so it links no caller either.
#
# rv64 owes it for the AMP window alone, and not for a hart count. Its raise names a dense hart
# index rather than an affinity a peer must publish, so it defers no target and there is no
# store-then-load pairing for a fence to serve; the publication it does owe is ordered inside
# kickos_rv64_doorbell_send by a `fence rw, ow` of its own, the CLINT sitting in an I/O PMA. So
# a multi-hart rv64 image links no caller, and a clause keyed on the hart count demands a symbol
# the linker is entitled to drop. The RP2350 and ESP32-C6 owe it for the AMP window alone too.
# An M-profile DMB has one defined option, SY; a seq_cst fence emits the reserved `dmb ish`.
#
# x86_64 owes a pair ahead of the WRMSR that sends its doorbell, Intel asking for both fences and
# AMD for the first.
# It runs no image, so it carries the host label.
set(_fence_full "")
set(_fence_refused "")
set(_fence_send "")
if(KICKOS_ARCH STREQUAL "armv8a" AND KICKOS_ARM64_GIC_VERSION EQUAL 3
   AND (KICKOS_AMP_NODE OR KICKOS_NUM_CORES GREATER 1))
  set(_fence_full "ish")
  set(_fence_refused "ishld ishst")
elseif(KICKOS_ARCH MATCHES "^rv(32|64)imac$" AND KICKOS_AMP_NODE)
  set(_fence_full "rw,rw")
  set(_fence_refused "r,r w,w rw,w r,rw")
elseif(KICKOS_ARCH STREQUAL "armv7m" AND KICKOS_AMP_NODE)
  set(_fence_full "sy")
elseif(KICKOS_ARCH STREQUAL "x86_64" AND KICKOS_KERNEL_CORES GREATER 1)
  set(_fence_full "mfence,lfence")
  set(_fence_refused "mfence lfence lfence,mfence")
  set(_fence_send _ZN6kickos6x86_6418apic_doorbell_sendEj wrmsr)
endif()
if(NOT _fence_full STREQUAL "")
  add_test(NAME ipi_fence
    COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_ipi_fence.sh"
            "$<TARGET_FILE:hello>" "${CMAKE_NM}" "${CMAKE_OBJDUMP}"
            "${_fence_full}" "${_fence_refused}" ${_fence_send})
  kickos_host_gate(ipi_fence)
endif()

# The store->load fence both sides of the rv64imac interrupt-controller handshake owe, read out
# of the linked image. Registered at every core count, and told the kernel-core count because
# the handshake's shape follows it: image-wide words at one kernel core, a post to the line's
# hart above it.
# It runs no image, so it carries the host label.
#
# rv64imac only. The other backends reach an interrupt controller in hardware and take no
# software handshake between two words; where one exists it is a different shape and this
# reader's word names do not occur.
if(KICKOS_ARCH STREQUAL "rv64imac")
  add_test(NAME rv64_irq_fence
    COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_rv64_irq_fence.sh"
            "$<TARGET_FILE:hello>" "${CMAKE_NM}" "${CMAKE_OBJDUMP}" "${KICKOS_KERNEL_CORES}")
  kickos_host_gate(rv64_irq_fence)
endif()

# The send and the rendezvous never entering the scheduler, and lx6's dispatch consuming the
# reschedule ask, read out of the linked image. Keyed on the kernel-core count: the ask and the
# dispatch's scheduler entry exist only where one kernel schedules more than one core.
# It runs no image, so it carries the host label.
if(KICKOS_KERNEL_CORES GREATER 1
   AND (KICKOS_ARCH STREQUAL "armv8a" OR KICKOS_ARCH STREQUAL "rv64imac"
        OR KICKOS_ARCH STREQUAL "lx6"))
  add_test(NAME doorbell_generic
    COMMAND "${PROJECT_SOURCE_DIR}/tests/static/check_doorbell_generic.sh"
            "$<TARGET_FILE:hello>" "${CMAKE_NM}" "${CMAKE_OBJDUMP}" "${KICKOS_ARCH}")
  kickos_host_gate(doorbell_generic)
endif()
