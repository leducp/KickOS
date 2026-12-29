# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# A packaged driver's readiness latch, never set and set late (tests/integration/check_sim_drvready.sh).
kickos_add_driver(latecon LOCAL SOURCES latecon.cc WINDOWS regs
                  BLOCK 64 INIT block_init BARRIER 1 READY "offsetof(Block, ready)"
                  POSTURE handover CONSOLE START latecon_start RIGHTS write
                  THREAD irq PRIORITY 1 ENTRY irq ARG block WINDOW regs CAPS notify:wait
                  THREAD service ENTRY service ARG block CAPS ep:wait)

add_executable(drvready main.cc)
kickos_app_system(drvready COMPOSITION system.yaml LOCAL_DRIVERS)
kickos_emit_image(drvready)
