# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# The system-call dispatch over the REAL kernel/syscall/syscall.cc and syscall_thread.cc on the
# K-seam, twice: at the translating posture, with the real address-space, domain and range
# layers under it over the common page-table editor and frame pool, sys_seam.cc answering the
# rest of the arch boundary; and at the preset's region posture, with region_seam.cc answering
# the arena. Both are compiled as the production kernel is: no case may reach a self-test
# symbol. Linked with --gc-sections, so only what a call reaches needs a seam; stub_seam.cc
# answers the rest of the dispatch.
include("${PROJECT_SOURCE_DIR}/tests/unit/common/host_image.cmake")
set(_k "${PROJECT_SOURCE_DIR}/kernel")
set(_common "${PROJECT_SOURCE_DIR}/tests/unit/common")
set(_sys_aspace "${_k}/syscall/syscall.cc" "${_k}/syscall/syscall_thread.cc"
                "${_k}/init/terminal.cc"
                "${_k}/syscall/syscall_mem.cc" "${_k}/syscall/syscall_dma.cc" "${_k}/mem/dma.cc"
                "${_k}/mem/aspace.cc" "${_k}/mem/vrange.cc" "${_k}/mem/ustack.cc"
                "${_k}/domain/domain.cc" "${_k}/thread/thread.cc" "${_k}/thread/tls.cc"
                "${_k}/thread/reent.cc" "${_common}/image_record_seam.cc"
                "${_k}/grant/grant.cc" "${_k}/syscall/word.cc" "${_k}/time/realtime.cc")
set(_sys_region "${_k}/syscall/syscall.cc" "${_k}/syscall/syscall_thread.cc"
                "${_k}/init/terminal.cc"
                "${_k}/syscall/syscall_mem.cc" "${_k}/syscall/syscall_dma.cc" "${_k}/mem/dma.cc"
                "${_k}/mem/ramown.cc" "${_k}/thread/thread.cc" "${_k}/thread/tls.cc"
                "${_k}/thread/reent.cc" "${_common}/image_record_seam.cc"
                "${_k}/grant/grant.cc" "${_k}/time/realtime.cc")
set_source_files_properties(${_sys_aspace} ${_sys_region} DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  PROPERTIES COMPILE_OPTIONS "-ffreestanding;-ffunction-sections;-fdata-sections")
kickos_add_kseam(kickos_kseam_sysdispatch
  EXTRA sys_seam.cc stub_seam.cc "${_common}/host_aspace.cc" "${_common}/host_frame_pool.cc"
        ${_sys_aspace}
  INCLUDES "${_k}/syscall" "${_common}" "${CMAKE_CURRENT_SOURCE_DIR}"
  POSTURE KICKOS_HAVE_ASPACE=1
          KICKOS_ARCH_ALIAS_DCACHE=1 KICKOS_ARCH_IRQ_WINDOW=1
          KSEAM_REAL_DOMAIN=1
          # The stub's two devices, the first with a block wider than one pass of a map.
          KICKOS_HAVE_DMA=1 KICKOS_SEAM_DMA_PAGES=40
          "KICKOS_SEAM_DMA={0x50000000u,0x1000u,KICKOS_SEAM_DMA_PAGES*4096u},{0x60000000u,0x40000u,4096u}")
set(KICKOS_SYSDISPATCH_IMAGE_BYTES 8192 CACHE INTERNAL "")
set(_image_bytes ${KICKOS_SYSDISPATCH_IMAGE_BYTES})
# The link of a gate over kickos_kseam_sysdispatch: its code span starts at `text`, `text_bytes`
# long, and g_sys_image is its data. Also called from tests/unit/captable.
function(kickos_sysdispatch_link gate text text_bytes)
  target_link_options(${gate} PRIVATE -Wl,--gc-sections)
  kickos_host_image(${gate} TEXT ${text} ${text_bytes} DATA g_sys_image ${KICKOS_SYSDISPATCH_IMAGE_BYTES})
  # The static regions a region backend names, which domain.cc's arch default still links: empty.
  target_link_options(${gate} PRIVATE
    -Wl,--defsym=__kickos_code_start=g_sys_image -Wl,--defsym=__kickos_code_end=g_sys_image
    -Wl,--defsym=__kickos_appdata_start=g_sys_image
    -Wl,--defsym=__kickos_appdata_end=g_sys_image)
endfunction()
kickos_add_unit_test(NAME sys_presync SOURCES presync_loop.cc
  DEFINITIONS SYS_IMAGE_BYTES=${_image_bytes}
  LIBRARIES kickos_kseam_sysdispatch)
kickos_add_unit_test(NAME sys_frame_space SOURCES frame_space.cc
  DEFINITIONS SYS_IMAGE_BYTES=${_image_bytes}
  LIBRARIES kickos_kseam_sysdispatch)
kickos_add_unit_test(NAME sys_word_ref SOURCES word_ref.cc
  DEFINITIONS SYS_IMAGE_BYTES=${_image_bytes}
  LIBRARIES kickos_kseam_sysdispatch)
# The PAGES budget of every frame a space's task causes to exist, its tables included.
kickos_add_unit_test(NAME sys_page_budget SOURCES page_budget.cc
  DEFINITIONS SYS_IMAGE_BYTES=${_image_bytes}
  LIBRARIES kickos_kseam_sysdispatch)
kickos_sysdispatch_link(sys_presync g_sys_image 0)
kickos_sysdispatch_link(sys_frame_space g_sys_image 0)
kickos_sysdispatch_link(sys_word_ref g_word_text 4096)
kickos_sysdispatch_link(sys_page_budget g_sys_image 0)
# A capability answered in the result registers, over the real endpoint calls, and a create whose
# out word is refused at the delivery.
kickos_add_unit_test(NAME sys_cap_deliver SOURCES cap_deliver.cc "${_k}/syscall/syscall_ipc.cc"
  DEFINITIONS SYS_IMAGE_BYTES=${_image_bytes}
  LIBRARIES kickos_kseam_sysdispatch)
kickos_sysdispatch_link(sys_cap_deliver g_sys_image 0)
# Two admissions of one budget, one parked at its first window outside the lock.
kickos_add_unit_test(NAME sys_budget_race SOURCES budget_race.cc
  DEFINITIONS SYS_IMAGE_BYTES=${_image_bytes}
  LIBRARIES kickos_kseam_sysdispatch)
kickos_sysdispatch_link(sys_budget_race g_sys_image 0)
# A window's memory type, admitted per address where a page entry carries none.
kickos_add_unit_test(NAME sys_memtype_admit SOURCES memtype_admit.cc
  DEFINITIONS SYS_IMAGE_BYTES=${_image_bytes}
  LIBRARIES kickos_kseam_sysdispatch)
kickos_sysdispatch_link(sys_memtype_admit g_sys_image 0)
# A device's DMA memory: its frames across every holder, its clear, its refusals.
kickos_add_unit_test(NAME sys_dma_space SOURCES dma_space.cc
  DEFINITIONS SYS_IMAGE_BYTES=${_image_bytes}
  LIBRARIES kickos_kseam_sysdispatch)
kickos_sysdispatch_link(sys_dma_space g_sys_image 0)
# A window a running task takes and gives back: its place, its passes, and a kill between two.
kickos_add_unit_test(NAME sys_window_space SOURCES window_space.cc
  DEFINITIONS SYS_IMAGE_BYTES=${_image_bytes}
  LIBRARIES kickos_kseam_sysdispatch)
kickos_sysdispatch_link(sys_window_space g_sys_image 0)

# The translating posture over the real console: a console driver's creator killed between two
# passes of its create.
kickos_add_kseam(kickos_kseam_sysdispatch_console
  EXTRA sys_seam.cc stub_seam.cc "${_common}/host_aspace.cc" "${_common}/host_frame_pool.cc"
        "${_k}/klib/kfmt.cc" "${_k}/init/console.cc" "${_k}/init/console_tx.cc"
        ${_sys_aspace}
  INCLUDES "${_k}/syscall" "${_common}" "${CMAKE_CURRENT_SOURCE_DIR}"
  POSTURE KICKOS_HAVE_ASPACE=1
          KICKOS_ARCH_ALIAS_DCACHE=1 KICKOS_ARCH_IRQ_WINDOW=1
          KSEAM_REAL_DOMAIN=1 KSEAM_REAL_CONSOLE=1)
kickos_add_unit_test(NAME sys_console_create SOURCES console_create.cc
  DEFINITIONS SYS_IMAGE_BYTES=${_image_bytes}
  LIBRARIES kickos_kseam_sysdispatch_console)
kickos_sysdispatch_link(sys_console_create g_sys_image 0)

# The translating posture at two kernel cores: a driver whose line's IRQ grace period only a peer
# core's dispatch holds open, the grace completing on its own and raising the INSTANCE watch.
kickos_add_kseam(kickos_kseam_sysdispatch_smp
  EXTRA sys_seam.cc stub_seam.cc "${_common}/host_aspace.cc" "${_common}/host_frame_pool.cc"
        ${_sys_aspace}
  INCLUDES "${_k}/syscall" "${_common}" "${CMAKE_CURRENT_SOURCE_DIR}"
  POSTURE KICKOS_HAVE_ASPACE=1
          KICKOS_ARCH_ALIAS_DCACHE=1 KICKOS_ARCH_IRQ_WINDOW=1
          KSEAM_REAL_DOMAIN=1
          KICKOS_NUM_CORES=2 KICKOS_KERNEL_CORES=2 KICKOS_MULTICORE_MODEL_SHARED=1)
kickos_add_unit_test(NAME sys_grace_drive SOURCES grace_drive.cc
  DEFINITIONS SYS_IMAGE_BYTES=${_image_bytes}
  LIBRARIES kickos_kseam_sysdispatch_smp)
kickos_sysdispatch_link(sys_grace_drive g_sys_image 0)
# A kernel copy into or out of a space other than the running thread's own, outside the lock.
kickos_add_unit_test(NAME sys_foreign_copy SOURCES foreign_copy.cc
  DEFINITIONS SYS_IMAGE_BYTES=${_image_bytes}
  LIBRARIES kickos_kseam_sysdispatch_smp)
kickos_sysdispatch_link(sys_foreign_copy g_sys_image 0)

kickos_add_kseam(kickos_kseam_sysdispatch_region
  EXTRA region_seam.cc stub_seam.cc ${_sys_region} "${_k}/irq/irq_pin.cc" ../irqpin/pin_model.cc
  INCLUDES "${_k}/syscall" "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../irqpin"
  # Eight pins, 6 being none, and a word of two selectors, both 0 for the GPIO: bits 6:4 where bit
  # 0 is set, 2 routing pin 1 to the stub's device; bits 11:8 where bit 7 is set, 3 routing any
  # pin to it. Pins 1 and 2 interrupt.
  POSTURE KICKOS_CHIP_PIN_COUNT=8 "KICKOS_PIN_PRESENT=0xBF," KICKOS_PIN_ANY=0xFFFF
          KICKOS_PIN_INTERRUPTS=1 KICKOS_PIN_CHANNEL_COUNT=6 "KICKOS_PIN_CHANNEL_ROWS={1,1,0},{2,2,0}"
          KICKOS_PIN_TRIGGERS=0x11E
          "KICKOS_PINMUX_SELECTORS={1,1,4,7},{0x80,0x80,8,15},"
          "KICKOS_PIN_FUNCTIONS={0xFFFF,0,0,0},{0xFFFF,1,0,0},{0xFFFF,1,3,0x50000000},{1,0,2,0x50000000},"
          # The stub's device, with a block of two regions.
          KICKOS_HAVE_DMA=1 "KICKOS_SEAM_DMA={0x50000000u,0x1000u,512u}")
kickos_add_unit_test(NAME sys_ram_clear SOURCES ram_clear.cc
  LIBRARIES kickos_kseam_sysdispatch_region)
kickos_add_unit_test(NAME sys_ram_life SOURCES ram_life.cc
  LIBRARIES kickos_kseam_sysdispatch_region)
kickos_add_unit_test(NAME spawn_unwind SOURCES spawn_unwind.cc task_stop.cc spawn_badge.cc spawn_stdout.cc program_create.cc
  driver_create.cc spawn_refs.cc
  LIBRARIES kickos_kseam_sysdispatch_region)
# The region posture with a data cache over the arena and the real domain layer: what a create owes
# its task's data block.
kickos_add_kseam(kickos_kseam_sysdispatch_region_dcache
  EXTRA region_seam.cc stub_seam.cc ${_sys_region} "${_k}/domain/domain.cc"
  INCLUDES "${_k}/syscall" "${CMAKE_CURRENT_SOURCE_DIR}"
  POSTURE KICKOS_ARCH_ARENA_DCACHE=1 KSEAM_REAL_DOMAIN=1)
kickos_add_unit_test(NAME sys_block_sync SOURCES block_sync.cc
  LIBRARIES kickos_kseam_sysdispatch_region_dcache)
# The static regions, empty.
target_link_options(sys_block_sync PRIVATE -Wl,--gc-sections
  -Wl,--defsym=__kickos_code_start=main -Wl,--defsym=__kickos_code_end=main
  -Wl,--defsym=__kickos_appdata_start=main -Wl,--defsym=__kickos_appdata_end=main)
# The region posture with the partition's user share in the arena, which the gate's link places
# at the address the share's constants name: a spawn's stack over the share, through the dispatch.
kickos_add_kseam(kickos_kseam_sysdispatch_region_share
  EXTRA region_seam.cc stub_seam.cc ${_sys_region}
  INCLUDES "${_k}/syscall" "${CMAKE_CURRENT_SOURCE_DIR}"
  POSTURE KICKOS_AMP_OWN_IMAGE=1
          KICKOS_AMP_NODE_ID=0
          KICKOS_AMP_USER_SHARE_ADDR=0x20010000
          KICKOS_AMP_USER_SHARE_SIZE=0x4000
          KSEAM_ARENA_AT=0x20000000)
kickos_add_unit_test(NAME sys_spawn_share SOURCES spawn_share.cc
  LIBRARIES kickos_kseam_sysdispatch_region_share)
target_link_options(sys_spawn_share PRIVATE -no-pie -Wl,--section-start=.kseam_arena=0x20000000)
# The fault dead-end of an emulated chip, whose arch_shutdown the seam answers.
kickos_add_unit_test(NAME sys_shutdown
  SOURCES shutdown.cc "${PROJECT_SOURCE_DIR}/arch/common/kfault_terminate_shutdown.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/arch/common"
  LIBRARIES kickos_kseam_sysdispatch_region)
# The fault dead-end of a real board, which blinks the LED its image names, or none.
foreach(_led IN ITEMS sys_led_terminate:KICKOS_LED_HIGH sys_led_none:KICKOS_LED_NONE)
  string(REPLACE ":" ";" _led "${_led}")
  list(GET _led 0 _gate)
  list(GET _led 1 _lit)
  kickos_add_unit_test(NAME ${_gate}
    SOURCES led_terminate.cc "${PROJECT_SOURCE_DIR}/arch/common/kfault_terminate_default.cc"
    LIBRARIES kickos_kseam_sysdispatch_region)
  target_compile_definitions(${_gate} PRIVATE PANIC_LED_LIT=${_lit})
endforeach()
# The wall clock's set, gated on AUTH_REALTIME alone, and its read over the monotonic clock.
kickos_add_unit_test(NAME sys_realtime SOURCES wall_clock.cc
  LIBRARIES kickos_kseam_sysdispatch_region)
# What a join answers of an exit: the code, to the threads of the target's own task alone.
kickos_add_unit_test(NAME sys_thread_join SOURCES thread_join.cc
  LIBRARIES kickos_kseam_sysdispatch_region)
# The priority and the policy of a thread of the caller's task, in every state it can be in, over the
# real timer: at one kernel core, and at two for a thread another core runs.
set(_sys_sched ${_sys_region} "${_k}/time/time.cc")
kickos_add_kseam(kickos_kseam_sysdispatch_sched
  EXTRA region_seam.cc stub_seam.cc ${_sys_sched}
  INCLUDES "${_k}/syscall" "${CMAKE_CURRENT_SOURCE_DIR}")
kickos_add_kseam(kickos_kseam_sysdispatch_sched_smp
  EXTRA region_seam.cc stub_seam.cc ${_sys_sched}
  INCLUDES "${_k}/syscall" "${CMAKE_CURRENT_SOURCE_DIR}"
  POSTURE KICKOS_NUM_CORES=2 KICKOS_KERNEL_CORES=2 KICKOS_MULTICORE_MODEL_SHARED=1)
foreach(_lib IN ITEMS kickos_kseam_sysdispatch_sched kickos_kseam_sysdispatch_sched_smp)
  target_compile_definitions(${_lib} PRIVATE KFIXTURE_REAL_TIME=1)
endforeach()
kickos_add_unit_test(NAME sys_thread_sched SOURCES thread_sched.cc
  LIBRARIES kickos_kseam_sysdispatch_sched)
kickos_add_unit_test(NAME sys_thread_sched_smp SOURCES thread_sched.cc
  LIBRARIES kickos_kseam_sysdispatch_sched_smp
  TEST_PREFIX smp.)
# A chain of loans through calls and a mutex, over the real endpoint calls: each way a link ends.
kickos_add_unit_test(NAME sys_call_chain SOURCES call_chain.cc "${_k}/syscall/syscall_ipc.cc"
  LIBRARIES kickos_kseam_sysdispatch_sched)
kickos_add_unit_test(NAME sys_call_chain_smp SOURCES call_chain.cc "${_k}/syscall/syscall_ipc.cc"
  LIBRARIES kickos_kseam_sysdispatch_sched_smp
  TEST_PREFIX smp.)
# What a waiter on a watch of a task's death lends to that task's threads.
kickos_add_unit_test(NAME sys_watch_loan SOURCES watch_loan.cc
  LIBRARIES kickos_kseam_sysdispatch_sched)
kickos_add_unit_test(NAME sys_watch_loan_smp SOURCES watch_loan.cc
  LIBRARIES kickos_kseam_sysdispatch_sched_smp
  TEST_PREFIX smp.)
# The peripheral calls' place gate, the register bound and what the seams are handed.
kickos_add_unit_test(NAME sys_periph_place SOURCES periph_place.cc
  LIBRARIES kickos_kseam_sysdispatch_region)
# A window a running task takes and gives back: its region, its place, what the unit holds.
kickos_add_unit_test(NAME sys_window_region SOURCES window_region.cc
  LIBRARIES kickos_kseam_sysdispatch_region)
# A task's device window where no memory protection is enforced.
kickos_add_kseam(kickos_kseam_sysdispatch_flat
  EXTRA region_seam.cc stub_seam.cc ${_sys_region}
  INCLUDES "${_k}/syscall" "${CMAKE_CURRENT_SOURCE_DIR}"
  POSTURE KICKOS_HAVE_MPU=0 KICKOS_MEMORY_ENFORCED=0)
kickos_add_unit_test(NAME sys_window_flat SOURCES window_flat.cc
  LIBRARIES kickos_kseam_sysdispatch_flat)
target_link_options(sys_window_flat PRIVATE -Wl,--gc-sections)
# The console write's wait flag, from the call's own argument.
kickos_add_unit_test(NAME sys_kconsole_flags SOURCES kconsole_flags.cc
  LIBRARIES kickos_kseam_sysdispatch_region)
# The watch call's spec, each kind's refusal order and disarm, and the events a TASK watch raises.
kickos_add_unit_test(NAME sys_watch_decode SOURCES watch_decode.cc
  LIBRARIES kickos_kseam_sysdispatch_region)
# The fused reply's null options, answered by the reply alone before any receive validation.
kickos_add_unit_test(NAME sys_reply_alone SOURCES reply_alone.cc
  LIBRARIES kickos_kseam_sysdispatch_region)
# The witness call's authority gate, with the witness kernel's dispatch arm and without it.
kickos_add_kseam(kickos_kseam_sysdispatch_region_witness
  EXTRA region_seam.cc stub_seam.cc witness_seam.cc ${_sys_region}
        "${_k}/syscall/syscall_witness.cc"
  INCLUDES "${_k}/syscall" "${CMAKE_CURRENT_SOURCE_DIR}"
  POSTURE KICKOS_WITNESS_UACCESS=1)
kickos_add_unit_test(NAME sys_witness_on SOURCES witness_gate.cc
  LIBRARIES kickos_kseam_sysdispatch_region_witness)
target_compile_definitions(sys_witness_on PRIVATE KICKOS_WITNESS_UACCESS=1)
kickos_add_unit_test(NAME sys_witness_off SOURCES witness_gate.cc
  LIBRARIES kickos_kseam_sysdispatch_region)
foreach(_gate IN ITEMS sys_ram_clear sys_ram_life spawn_unwind sys_shutdown sys_led_terminate sys_led_none sys_realtime sys_thread_join sys_periph_place sys_kconsole_flags sys_watch_decode sys_witness_on
                       sys_witness_off sys_spawn_share sys_window_region sys_thread_sched sys_thread_sched_smp
                       sys_call_chain sys_call_chain_smp sys_watch_loan sys_watch_loan_smp)
  target_link_options(${_gate} PRIVATE -Wl,--gc-sections)
endforeach()

# kernel/init/terminal.cc alone, as two kernels of one image have it, each the owner of its reset.
kickos_add_unit_test(NAME terminal_two_kernels
  SOURCES two_kernels.cc "${_k}/init/terminal.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/tests/unit/common"
  POSTURE KICKOS_MULTI_INSTANCE=1 KICKOS_MAX_INSTANCES=2 KICKOS_AMP_NODES=2
          KICKOS_AMP_RESET_OWNER=amp::self\(\)
          KICKOS_AMP_NODE=1 KICKOS_AMP_OWN_IMAGE=0 KICKOS_NUM_CORES=2)
