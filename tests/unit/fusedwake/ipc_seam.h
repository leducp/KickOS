// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_TESTS_UNIT_FUSEDWAKE_IPC_SEAM_H
#define KICKOS_TESTS_UNIT_FUSEDWAKE_IPC_SEAM_H

#include <stdint.h>

namespace kickos::testfix
{
    // Address to reject during validation; zero rejects nothing. This lets
    // tests reject buf while accepting opts. Tests must clear it themselves;
    // KSeam reset does not clear this state.
    extern uintptr_t g_ipc_seam_refuse_rw;    // user_readable_ok, user_readable_and_writable_ok
    extern uintptr_t g_ipc_seam_refuse_write; // kaccess_to_user and ep_copy, by destination
    extern uintptr_t g_ipc_seam_refuse_read;  // kaccess_from_user and ep_copy, by source
    // Becomes g_ipc_seam_refuse_write at the next ep_copy: a word that turns unwritable mid-call.
    extern uintptr_t g_ipc_seam_refuse_write_from_copy;
    // kstore_admitted, by base: a buffer the map loaded now does not hold writable.
    extern uintptr_t g_ipc_seam_refuse_store;
}

#endif
