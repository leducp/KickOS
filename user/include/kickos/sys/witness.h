// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The witness kernels' system calls. KOS_SYS_WITNESS_UACCESS is a ring-0 access to a user
// pointer, made on purpose: only a kernel configured by tests/integration/check_uaccess.sh
// carries it, and its banner says `witness uaccess`. KOS_SYS_WITNESS_REWINDS answers the
// switcher's rewind count: only a kernel configured by tests/integration/check_rewind.sh carries
// it, and its banner says `witness rewind`. KOS_SYS_WITNESS_AMP_GATE has an AMP node's kernel store
// where it has no business: only a kernel configured by tests/integration/check_amp_gate.sh carries
// it.

#ifndef KICKOS_SYS_WITNESS_H
#define KICKOS_SYS_WITNESS_H

#ifndef KICKOS_WITNESS_UACCESS
#define KICKOS_WITNESS_UACCESS 0
#endif

#ifndef KICKOS_WITNESS_REWIND
#define KICKOS_WITNESS_REWIND 0
#endif

#ifndef KICKOS_WITNESS_AMP_GATE
#define KICKOS_WITNESS_AMP_GATE 0
#endif

// The word each node's kernel holds for a peer to store to, and what it holds at boot.
#define KOS_WITNESS_GATE_WORD 0x600DF00Du

enum kos_witness_amp_gate_op
{
    KOS_WITNESS_GATE_ADDR = 0,  // the word's physical address
    KOS_WITNESS_GATE_READ = 1,  // what it holds
    KOS_WITNESS_GATE_STORE = 2, // 0 once the kernel has stored `value` at the physical address, through
                                //   a translation root of its own making that maps all of memory
    KOS_WITNESS_GATE_NESTED = 3, // the kernel ends by a trap taken on its trap stack
    KOS_WITNESS_GATE_MACHINE = 4 // and by one that its machine mode takes
};

// Each a ring-0 touch of uaddr at a different point. Append new values.
enum kos_witness_uaccess_op
{
    KOS_WITNESS_UREAD_NOW = 0,         // a read on the fresh entry from user mode
    KOS_WITNESS_UWRITE_NOW = 1,        // a write of 0xA5 on the fresh entry
    KOS_WITNESS_UREAD_AFTER_PARK = 2,  // a read once a sleep of ns has parked and resumed the
                                       //   caller, through the frame its switch built
    KOS_WITNESS_UREAD_SPACELESS = 3,   // a read under the root a core installs when no space
                                       //   is its own
    KOS_WITNESS_UREAD_AT_FAULT_EXIT = 4, // arms a read of uaddr in the fault-exit stub, which the
                                         //   caller then reaches by faulting: the frame the kill
                                         //   redirect built
    KOS_WITNESS_UFETCH_NOW = 5,          // a call to uaddr, user text returning a byte, on the
                                         //   fresh entry
    KOS_WITNESS_UREAD_IN_TIMER_IRQ = 6   // arms a read of uaddr in the first timer interrupt,
                                         //   at least ns ahead, that takes the caller on any
                                         //   core with the flag lifting the guard set; one
                                         //   finding it clear moves the due time ns on: the
                                         //   entry from user mode an interrupt builds
};

#endif
