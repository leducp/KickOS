# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

kickos_host_directory()

# The posture every test here starts from: a kernel that gives its threads no libc state, no
# thread_local and no kernel stack block, which a test of one of them states itself. The sim's own
# has all three. KICKOS_UNIT_KERNEL_DEFS is kickos_kernel's definitions under it.
set(_unit_posture KICKOS_TLS=0 KICKOS_LIBC_REENT=0 KICKOS_REENT_PER_THREAD=0
                  KICKOS_REENT_CARVE_MAX=0 KICKOS_KERNEL_STACKS=0)
set(_unit_re "^KICKOS_(TLS|TLS_STRIDE|TLS_STRIDE_LOG2|LIBC_REENT|REENT_PER_THREAD|REENT_CARVE_MAX|KERNEL_STACKS)=")
get_directory_property(_unit_defs COMPILE_DEFINITIONS)
list(FILTER _unit_defs EXCLUDE REGEX "${_unit_re}")
set_directory_properties(PROPERTIES COMPILE_DEFINITIONS "${_unit_defs};${_unit_posture}")
set(KICKOS_UNIT_KERNEL_DEFS
    "$<FILTER:$<TARGET_PROPERTY:kickos_kernel,COMPILE_DEFINITIONS>,EXCLUDE,${_unit_re}>")

# These standalone programs and Python checks do not require GTest.
add_subdirectory(telemetry)
add_subdirectory(imagecheck)

if(KICKOS_BUILD_UNIT_TESTS)
  # kickos_add_kseam(<name> [POSTURE <MACRO=VALUE>...] [EXTRA <cc...>] [INCLUDES <dirs...>])
  #   The K-seam fixture (tests/unit/kfixture) over the kernel's stateful core, at a posture,
  #   with EXTRA translation units beside it. klock.cc is listed at every posture: below two
  #   kernel cores it compiles to nothing. A posture linking the real console.cc takes its
  #   kpanic from there, and one linking the real word.cc or syscall_mem.cc its mutex word
  #   access (word_seam.cc's definitions are weak, as range_seam.cc's).
  function(kickos_add_kseam name)
    cmake_parse_arguments(KS "" "" "POSTURE;EXTRA;INCLUDES" ${ARGN})
    set(_fx "${PROJECT_SOURCE_DIR}/tests/unit/kfixture")
    set(_k "${PROJECT_SOURCE_DIR}/kernel")
    set(_common "")
    if(NOT "KSEAM_REAL_CONSOLE=1" IN_LIST KS_POSTURE)
      list(APPEND _common "${PROJECT_SOURCE_DIR}/tests/unit/common/kpanic_seam.cc")
    endif()
    kickos_add_kernel_host_lib(${name}
      SOURCES "${_fx}/kfixture.cc" "${_fx}/karch_seam.cc" "${_fx}/word_seam.cc"
        "${_fx}/range_seam.cc" ${_common}
        ${KS_EXTRA}
        "${_k}/sched/sched.cc" "${_k}/sched/policy_fifo_rr.cc" "${_k}/sync/sync.cc"
        "${_k}/sync/klock.cc" "${_k}/thread/park.cc" "${_k}/syscall/cap.cc"
        "${_k}/task/task.cc" "${_k}/irq/irq.cc" "${_k}/irq/irq_route.cc"
        "${_k}/notify/notify.cc" "${_k}/notify/watch.cc" "${_k}/task/start_watch.cc"
        "${_k}/init/instance.cc" "${_k}/init/fault.cc"
        "${_k}/klib/slotpool.cc"
        "${PROJECT_SOURCE_DIR}/arch/common/arch_irq_line_core_default.cc"
      INCLUDES "${_fx}" ${KS_INCLUDES}
      POSTURE ${KS_POSTURE})
  endfunction()

  set(_cs "${PROJECT_SOURCE_DIR}/tests/unit/consoleseam")
  set(_console_alone "${_cs}/console_alone.cc" "${_cs}/console_leaves.cc"
                     "${PROJECT_SOURCE_DIR}/lib/libc/fmt.cc")
  set(_console_seam "${_cs}/console_seam.cc" "${_cs}/ring_leaves.cc" "${_cs}/console_leaves.cc"
                    "${PROJECT_SOURCE_DIR}/lib/libc/fmt.cc")

  # Independent targets; consumers of shared fixture libraries follow their providers.
  foreach(_unit IN ITEMS
      amphold amprelay ampreset ampshare ampwindow arm64el2 atomiccas c6apm ccrbringup clkanchor clockbringup consolebaud consoleline
      consoleown consolering consoletxsmp ctxredirect cv1800beth cv1800bi2c cv1800bspi cv1800busb dcacheplan
      deathspace doorbell drvbringup espuartroute f411pinmux fastrefuse faultline flashmmu frame fusedwake gthrtimed gpio grantaperture grantlookup
      grantnocache
      heapbreak i2cclass i2cprogram imagecrt0 imx8mppinmux imx8mpwdog imxrtgate initwalk irqquiesce isrresume kstring
      k64fpinmux k64fsysmpu mapexec mapfence mapshoot mpuoverlap mpuskip mtimeconv padword pinirq placeadmit presync ramalign ramowner regionsync
      reschedowed rp2350gate rp2xxxbringup rv64plic simfsbase slotpool
      spiprogram
      stdoutwrite taskbudget taskcreate uartclass uartprogram usbconprogram useratomic usersem valuecall vrange windowholder wrapextend)
    add_subdirectory(${_unit})
  endforeach()

  # Define providers first so kickos_add_unit_test can read their configuration
  # macros and avoid conflicts with preset definitions.
  add_subdirectory(kfixture)
  foreach(_unit IN ITEMS
      cancelkind capbadge capsweep consolepub faultrecord faultstacktop irqbindown irqpin libclock lockid parkresult priodonor rangecheck
      rrlanding rrslice schedwake slayhook taskdeath taskpool v6mframe wildstack windowclose wordref)
    add_subdirectory(${_unit})
  endforeach()

  add_subdirectory(exitquiesce)
  add_subdirectory(reentseat)
  add_subdirectory(sysdispatch)
  add_subdirectory(captable)
  foreach(_unit IN ITEMS consolehold irqlinecore parkdeath placement schedring semtimed ktime
      mutextimed usercond slaypeer tlscarve)
    add_subdirectory(${_unit})
  endforeach()
endif()
