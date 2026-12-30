# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc

# Two capability sweeps in flight at once. Host-only of necessity: instrumented counters put
# the concurrent path at zero hits across the whole on-target suite, and forcing it there
# needs a spin in the chunk gap plus every churner made RR: a geometry no board ships.
kickos_add_unit_test(NAME cap_sweep SOURCES nested_teardown.cc
  LIBRARIES kickos_kseam)

# What siblings see of the one table their task has, and what each thread's end does to it.
kickos_add_unit_test(NAME task_table SOURCES task_table.cc
  LIBRARIES kickos_kseam)

# The drains that refuse many parked senders in one masked span, counted in queue searches.
# Needs kickos_kseam_ipc_smp (tests/unit/fusedwake).
kickos_add_unit_test(NAME refuse_drain SOURCES refuse_drain.cc
  INCLUDES "${PROJECT_SOURCE_DIR}/kernel/syscall"
  LIBRARIES kickos_kseam_ipc_smp)
target_link_options(refuse_drain PRIVATE "LINKER:--wrap=_ZN6kickos14wq_pop_highestERNS_4ListE")
