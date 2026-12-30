# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Ownership gate for kernel/init/console.cc: who may poke the UART, and when. The real
# translation unit is compiled in and given a recording arch seam, arch_irq_save included;
# tests/unit/consoleseam/console_alone.cc answers what the three console.cc-alone gates below
# do not record.
#
# It takes the kernel target's include path and definitions verbatim (KICKOS_CONSOLE_CHIP
# among them) but NOT its compile options: -ffreestanding describes an image with no host
# libc and this is a hosted program.
#
# HOST-ONLY: it defines the arch and console_tx seam names an image resolves from its own
# backend, and the injected flip needs a stub arch_irq_save.
#
# lib/rtt.cc is in SOURCES because a telemetry board's definitions carry
# KICKOS_CONSOLE_RTT, which compiles console.cc's RTT arm and with it a call to
# kickos_rtt_write. The real ring is a plain RAM buffer reading no clock and calling no arch
# seam, so it links here unchanged. That arm also brackets itself in its own IrqLock ahead of
# the chip path, which consumes a mask gap; publish_handoff.cc offsets its gap ordinals by
# that, so both console postures race the window each test names.
kickos_add_unit_test(NAME console_ownership
  SOURCES console_ownership.cc ${_console_alone}
          "${PROJECT_SOURCE_DIR}/kernel/init/console.cc"
          "${PROJECT_SOURCE_DIR}/lib/rtt.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/tests/unit/common"
  KERNEL)

# Both console translation units compiled together: kernel/init/console.cc (ownership) and
# kernel/init/console_tx.cc (the ring), so the publish sequence and the ring producer race
# each other rather than a stub. Include path, definitions and compile options as above.
#
# HOST-ONLY: the publish must land inside a specific mask gap of the writer it races, which
# needs an instrumented arch_irq_save/restore and no second thread.
#
# panic_race.cc: a panic landing between a writer's ownership read and its insert.
#
# clock_retune.cc: kernel/time/clock_select.cc's console coherence, the ownership it refuses on
# and the ring it keeps across the retune.
#
# masked_window.cc: the interrupt-masked window of console_tx_insert_line, which any
# unprivileged thread drives through kos_kconsole_write. Host-only: the metric is bytes pushed
# per masked span, and no board can report that without an instrumented mask.
kickos_add_unit_test(NAME console_publish_handoff
  SOURCES publish_handoff.cc masked_window.cc panic_race.cc clock_retune.cc
          ${_console_seam}
          "${PROJECT_SOURCE_DIR}/kernel/irq/irq_route.cc"
          "${PROJECT_SOURCE_DIR}/kernel/init/console.cc"
          "${PROJECT_SOURCE_DIR}/kernel/init/console_tx.cc"
          "${PROJECT_SOURCE_DIR}/kernel/time/clock_select.cc"
          "${PROJECT_SOURCE_DIR}/lib/rtt.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/tests/unit/consoleseam" "${PROJECT_SOURCE_DIR}/tests/unit/common"
  KERNEL)

# kernel/init/console.cc's polled line writer at a CRLF console's posture.
# terminal_paths.cc: which of kernel/init/console.cc's ends takes the terminal outcome.
kickos_add_unit_test(NAME console_line_sync
  SOURCES line_sync.cc terminal_paths.cc ${_console_alone}
          "${PROJECT_SOURCE_DIR}/kernel/init/console.cc"
          "${PROJECT_SOURCE_DIR}/lib/rtt.cc"
  POSTURE KICKOS_CONSOLE_CRLF=1)

# The same translation unit as two kernels of one process have it.
kickos_add_unit_test(NAME console_two_kernels
  SOURCES two_kernels.cc ${_console_alone}
          "${PROJECT_SOURCE_DIR}/kernel/init/console.cc"
          "${PROJECT_SOURCE_DIR}/lib/rtt.cc"
  INCLUDES "${PROJECT_SOURCE_DIR}/tests/unit/common"
  POSTURE KICKOS_MULTI_INSTANCE=1 KICKOS_MAX_INSTANCES=2 KICKOS_AMP_NODES=2
          KICKOS_AMP_NODE=1 KICKOS_AMP_OWN_IMAGE=0 KICKOS_NUM_CORES=2)
