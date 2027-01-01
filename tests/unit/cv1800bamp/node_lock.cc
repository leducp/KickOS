// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The lock of the CV1800B's two kernels (node_lock.h) over the clock and reset words both change, with a
// thread for each node.

#include "arch/riscv/chip/cv1800b/i2c_gate.h"
#include "arch/riscv/chip/cv1800b/node_lock.h"

#include <gtest/gtest.h>

#include <stdint.h>

#include <atomic>
#include <map>
#include <thread>

namespace
{
    namespace gate = kickos::cv1800b::i2c_gate;
    using kickos::cv1800b::NodeLock;

    constexpr uint32_t ROUNDS = 20000u;

    std::map<uintptr_t, std::atomic<uint32_t>> g_regs;
    NodeLock g_lock;

    template <typename Pair>
    struct NodeLocked
    {
        explicit NodeLocked(uint32_t self) : self_{self} { g_lock.take<Pair>(self); }
        ~NodeLocked() { g_lock.give<Pair>(self_); }
        uint32_t const self_;
    };

    // The two nodes run at once.
    struct Threads
    {
        static void fence() { std::atomic_thread_fence(std::memory_order_seq_cst); }
        static bool peer_runs()
        {
            std::this_thread::yield();
            return true;
        }
    };

    // Node 0 alone, with what node 1 does written into its fences.
    struct Alone
    {
        static inline uint32_t fences;
        static inline uint32_t held_at_fence; // how many of them saw node 0 want the lock
        static inline bool peer_comes;        // node 1 asks for the lock right behind node 0
        static inline uint32_t asked;
        static inline uint32_t stops_at; // the question that node 1 has stopped by

        static void reset()
        {
            g_lock.wants[0].store(0u);
            g_lock.wants[1].store(0u);
            g_lock.turn.store(0u);
            fences = 0u;
            held_at_fence = 0u;
            peer_comes = false;
            asked = 0u;
            stops_at = UINT32_MAX;
        }

        static void fence()
        {
            fences++;
            held_at_fence += g_lock.wants[0].load();
            if (peer_comes and fences == 1u)
            {
                g_lock.wants[1].store(1u);
                g_lock.turn.store(0u);
            }
        }

        static bool peer_runs()
        {
            asked++;
            return asked < stops_at;
        }
    };

    uint32_t switch_often(uint32_t node, uint32_t controller)
    {
        uint32_t const own = gate::RSTN_0_I2C0 << controller;
        uint32_t lost = 0u;
        for (uint32_t i = 0u; i < ROUNDS; i++)
        {
            {
                NodeLocked<Threads> const lock{node};
                (void)gate::enable(0u, controller);
            }
            std::this_thread::yield();
            if ((g_regs[gate::SOFT_RSTN_0].load() & own) == 0u)
            {
                lost++;
            }
            {
                NodeLocked<Threads> const lock{node};
                gate::reset(0u, controller);
            }
            std::this_thread::yield();
            if ((g_regs[gate::SOFT_RSTN_0].load() & own) != 0u)
            {
                lost++;
            }
        }
        return lost;
    }
}

uint32_t mmio_read(uintptr_t addr, uint32_t)
{
    uint32_t const value = g_regs.at(addr).load();
    std::this_thread::yield();
    return value;
}

void mmio_write(uintptr_t addr, uint32_t, uint32_t value)
{
    g_regs.at(addr).store(value);
}

TEST(Cv1800bNodeLock, NeitherNodeLosesABitTheOtherSets)
{
    Alone::reset();
    for (uintptr_t const at : {gate::CLK_EN_1, gate::CLK_EN_3, gate::CLK_BYP_0, gate::SOFT_RSTN_0})
    {
        g_regs[at] = 0u;
    }
    uint32_t lost = 0u;
    std::thread second([&lost] { lost = switch_often(1u, 3u); });
    EXPECT_EQ(switch_often(0u, 2u), 0u);
    second.join();
    EXPECT_EQ(lost, 0u);
}

TEST(Cv1800bNodeLock, AFreeLockAsksNothingOfThePeer)
{
    Alone::reset();
    {
        NodeLocked<Alone> const lock{0u};
        EXPECT_EQ(g_lock.wants[0].load(), 1u);
        EXPECT_EQ(Alone::fences, 2u) << "one ahead of the look at the peer, one ahead of the registers";
    }
    EXPECT_EQ(g_lock.wants[0].load(), 0u);
    EXPECT_EQ(Alone::fences, 3u);
    EXPECT_EQ(Alone::held_at_fence, 3u) << "the registers are written before the lock is let go";
    EXPECT_EQ(Alone::asked, 0u);
}

TEST(Cv1800bNodeLock, ThePeerThatComesSecondLetsTheFirstIn)
{
    Alone::reset();
    Alone::peer_comes = true;
    Alone::stops_at = 100u;
    NodeLocked<Alone> const lock{0u};
    EXPECT_EQ(Alone::asked, 0u);
}

TEST(Cv1800bNodeLock, ALockItsHolderDiedWithIsTakenOverAndOnlyThen)
{
    Alone::reset();
    g_lock.wants[1].store(1u);
    Alone::stops_at = 5u;
    for (uint32_t i = 0u; i < 3u; i++)
    {
        NodeLocked<Alone> const lock{0u};
        EXPECT_EQ(Alone::asked, 5u + i) << "it waited for as long as the holder ran, and never again";
    }
}
