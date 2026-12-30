// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// KOS_SYS_WITNESS_AMP_GATE: a store of this node's kernel into memory it does not own, made on
// purpose. Built only into the partition gate witness's own kernels (<kickos/sys/witness.h>). Where
// the hardware holds a node to its own memory the store faults and this kernel stops; where it does
// not, the store lands and the caller goes on.

#include <kickos/arch/arch.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/witness.h>

#include "syscall_internal.h"

#if not KICKOS_WITNESS_AMP_GATE
#error "syscall_witness_amp_gate.cc is the partition gate witness's alone"
#endif

namespace kickos
{
    namespace
    {
        // volatile: a peer's kernel is what may write it.
        uint32_t volatile g_gate_word = KOS_WITNESS_GATE_WORD;
    }

    int64_t witness_amp_gate(uintptr_t op, uintptr_t at, uintptr_t value)
    {
        switch (op)
        {
            case KOS_WITNESS_GATE_ADDR:
            {
                return static_cast<int64_t>(arch_witness_phys(const_cast<uint32_t const*>(&g_gate_word)));
            }
            case KOS_WITNESS_GATE_READ:
            {
                return g_gate_word;
            }
            case KOS_WITNESS_GATE_STORE:
            {
                arch_witness_wild_store(at, static_cast<uint32_t>(value));
                return 0;
            }
            case KOS_WITNESS_GATE_NESTED:
            {
                arch_witness_trap_on_trap_stack();
                return 0;
            }
            case KOS_WITNESS_GATE_MACHINE:
            {
                arch_witness_machine_trap();
                return 0;
            }
            default:
            {
                return -KOS_EINVAL;
            }
        }
    }
}
