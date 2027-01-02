# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2027 Philippe Leduc
#
# The Thread-Metric suite over KickOS's public calls. Its own files are not in this tree:
# THREAD_METRIC_DIR names the package conan/thread-metric makes, or a checkout of
# https://github.com/sysprog21/thread-metric-benchmark.

set(THREAD_METRIC_SECONDS 30 CACHE STRING "Seconds a Thread-Metric image counts operations for")

function(threadmetric_image name source)
  add_executable(${name} tm_port.cc "${source}" "${THREAD_METRIC_DIR}/src/tm_report.c")
  target_include_directories(${name} PRIVATE "${THREAD_METRIC_DIR}/include")
  target_compile_definitions(${name} PRIVATE
    TM_TEST_DURATION=${THREAD_METRIC_SECONDS} TM_TEST_CYCLES=1 ${ARGN})
  kickos_app_system(${name} COMPOSITION system.yaml SYSTEM threadmetric_system)
  set_property(GLOBAL APPEND PROPERTY THREADMETRIC_IMAGES ${name})
  kickos_emit_image(${name})
endfunction()

foreach(_test basic_processing cooperative_scheduling preemptive_scheduling message_processing
              synchronization_processing memory_allocation)
  threadmetric_image(tm_${_test} "${THREAD_METRIC_DIR}/src/${_test}.c")
endforeach()
foreach(_test interrupt_processing interrupt_preemption_processing)
  threadmetric_image(tm_${_test} "${THREAD_METRIC_DIR}/src/${_test}.c" TM_IRQ_DIRECT=1)
  threadmetric_image(tm_${_test}_thread "${THREAD_METRIC_DIR}/src/${_test}.c")
endforeach()

# Each way one thread wakes another, as KickOS's own calls do it.
threadmetric_image(tm_pair_semaphore pair.c PAIR_WAKE=semaphore_post PAIR_WAIT=semaphore_wait)
threadmetric_image(tm_pair_notify pair.c PAIR_WAKE=notify_raise PAIR_WAIT=notify_wait)
threadmetric_image(tm_pair_message pair.c PAIR_WAKE=queue_send PAIR_WAIT=queue_receive)
threadmetric_image(tm_pair_ring pair.c PAIR_WAKE=ring_send PAIR_WAIT=ring_receive)
threadmetric_image(tm_pair_interrupt pair.c PAIR_WAKE=interrupt_raise PAIR_WAIT=notify_wait)
# What tm_pair_interrupt spends in the system call that raises the line: a device spends none of it.
threadmetric_image(tm_raise pair.c PAIR_WAKE=interrupt_raise PAIR_WAIT=never)
