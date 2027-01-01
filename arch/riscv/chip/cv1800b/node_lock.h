// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What keeps the two kernels of an AMP pair from losing each other's bits in a register that both read,
// change and write back. Peterson's algorithm, of loads and stores alone: on the uncached memory the nodes
// share an amoadd faults, and an sc succeeds over the other core's store (measured).

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_NODE_LOCK_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_NODE_LOCK_H

#include <kickos/sys/atomic.h>

#include <stdint.h>

namespace kickos::cv1800b
{
    // In the memory both nodes write, free when it is zero. INTERRUPTS ARE MASKED FROM take TO give, or the
    // peer waits for as long as this node runs something else. `Pair::fence` orders device accesses too, and
    // `Pair::peer_runs` answers false once the peer has said that it stopped: a lock it died with is then
    // taken over.
    struct NodeLock
    {
        template <typename Pair>
        void take(uint32_t self)
        {
            uint32_t const peer = 1u - self;
            wants[self].store(1u);
            turn.store(peer);
            Pair::fence();
            while (wants[peer].load() != 0u and turn.load() == peer and Pair::peer_runs())
            {
            }
            Pair::fence();
        }

        template <typename Pair>
        void give(uint32_t self)
        {
            Pair::fence();
            wants[self].store(0u);
        }

        Atomic<uint32_t, Order::ACQUIRE | Order::RELEASE> wants[2];
        Atomic<uint32_t, Order::ACQUIRE | Order::RELEASE> turn; // the node that goes first if both want it
    };
}

#endif
