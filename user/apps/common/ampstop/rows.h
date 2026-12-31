// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The partition region of the ampstop images, `/shm/ampstop`: one row per node, written by that
// node's tasks alone.

#ifndef KICKOS_USER_APPS_COMMON_AMPSTOP_ROWS_H
#define KICKOS_USER_APPS_COMMON_AMPSTOP_ROWS_H

#include <stdint.h>
#include <stdio.h>

#include <kickos/apps/given.h>
#include <kickos/amp.h>
#include <kickos/sys.h>

namespace ampstop
{
    constexpr uint32_t SELF = KOS_AMP_SELF_NODE;
    constexpr uint32_t NODES = KICKOS_AMP_NODES;
    // One task each. Node 1 of a pair serves three ports, so its lane has one slot, which the first
    // keeps: the others wait for it.
    constexpr uint32_t CALLERS = 4;

    // What the emulator ends with, plus the node that ended it: no other node's end reads the same,
    // and a node with no console of its own says no more than this once its relay's node stopped.
    constexpr int LAST_STATUS = 40;

    constexpr uint64_t POLL_NS = 5ull * 1000ull * 1000ull;

    constexpr unsigned char OP_ECHO = 1;
    constexpr unsigned char OP_KEEP = 2; // never answered

    // A caller's word: 0, then ENTERED, then ENDED with the error it ended with.
    constexpr uint32_t ENTERED = 1u;
    constexpr uint32_t ENDED = 0x10000u;

    struct Row
    {
        uint32_t serving; // it receives on its port, and will stop
        uint32_t go;      // bit n: its callers may call node n
        uint32_t parked;  // bit n: its callers are parked on node n
        uint32_t caller[NODES][CALLERS];
        uint32_t watching; // its watcher is about to sleep
        uint32_t told;     // bit n: node n's stop woke its watcher
        uint32_t rsv[27 - NODES * CALLERS];
    };
    static_assert(sizeof(Row) == 128u, "a row is two lines of its own");

    inline Row* rows()
    {
        struct kos_window region;
        if (kos_find_memory("/shm/ampstop", &region) != 0 or region.size < NODES * sizeof(Row))
        {
            return nullptr;
        }
        return static_cast<Row*>(region.address);
    }

    inline void set(uint32_t* word, uint32_t v)
    {
        __atomic_store_n(word, v, __ATOMIC_RELEASE);
    }

    inline uint32_t get(uint32_t const* word)
    {
        return __atomic_load_n(word, __ATOMIC_ACQUIRE);
    }

    // The capability for the first port the partition names `node`.
    inline kos_cap_t crossing(uint32_t node)
    {
        for (uint32_t i = 0; i < KOS_AMP_PORT_COUNT; i++)
        {
            if (kos_amp_entry_node(i) == node)
            {
                char name[16];
                (void)snprintf(name, sizeof(name), "/amp/%u", static_cast<unsigned>(kos_amp_entry_port(i)));
                if (node == SELF)
                {
                    return kickos::apps::served(name);
                }
                return kickos::apps::endpoint(name);
            }
        }
        return KOS_CAP_NONE;
    }

    // The message names its node and `index`, its sender there.
    inline int32_t keep(kos_cap_t ep, bool send, kos_monotonic_t until, uint32_t index)
    {
        unsigned char msg[4] = {OP_KEEP, static_cast<unsigned char>(SELF), static_cast<unsigned char>(index), 0};
        if (send)
        {
            return kos_send(ep, msg, sizeof(msg), until);
        }
        return kos_call(ep, msg, sizeof(msg), sizeof(msg), until);
    }
}

#endif
