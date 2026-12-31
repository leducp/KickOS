// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Every node of the partition runs this image. All but AMPSTOP_LAST end their kernel, one after
// the other, the highest first, by a panic or by an ordered shutdown, while every node that still
// runs has calls and sends with no deadline parked on it (caller.cc) and a task asleep that watches it
// (watcher.cc). Each call and send must end with -KOS_EPIPE, each later one must be refused the same way,
// the watcher must be woken, and the next node to stop still answers.
// A node that was never loaded reads as stopped from the start: its watcher is told, and nobody parks on it.
// Each node leaves a send and, where the lane has room, a call behind on the last one, which nobody
// there receives before the stop: the send must still be taken afterwards, and the call must be gone.

#include "rows.h"

#include <stdlib.h>

using namespace ampstop;

namespace
{
    constexpr uint32_t LAST = AMPSTOP_LAST;

    // The callers outrank this task: once each has entered, a sleep leaves them parked.
    constexpr uint64_t PARK_NS = 200ull * 1000ull * 1000ull;

    constexpr uint64_t SETTLE_NS = 1000ull * 1000ull * 1000ull;

    Row* g_rows = nullptr;

    void wait_bit(uint32_t const* word, uint32_t bit)
    {
        while ((get(word) & bit) == 0u)
        {
            kos_sleep_for(kos_ns(POLL_NS));
        }
    }

    // The next node to stop after `node`, the highest of those left.
    uint32_t next_victim(uint32_t node)
    {
        while (node != 0u)
        {
            node--;
            if (node != LAST)
            {
                return node;
            }
        }
        return NODES;
    }

    void give_up(char const* what, long rc)
    {
        printf("ampstop: node %u: %s, %ld\n", static_cast<unsigned>(SELF), what, rc);
        exit(1);
    }

    int32_t receive_now(unsigned char (&msg)[4], kos_reply_recv_opts* opts)
    {
        kos_reply_recv_opts_init(opts, crossing(SELF), 0, KOS_POLL);
        return kos_reply_recv(KOS_REPLY_NONE, msg, kos_call_lens_pack(0, sizeof(msg)), opts);
    }

    void take_what_is_left(uint32_t victim)
    {
        unsigned char msg[4] = {};
        kos_reply_recv_opts opts;
        int32_t const n = receive_now(msg, &opts);
        if (n != static_cast<int32_t>(sizeof(msg)))
        {
            give_up("the send left behind was not taken, rc", n);
        }
        if (msg[0] != OP_KEEP or msg[1] != victim or msg[2] != 1u or opts.info.reply_to != KOS_REPLY_NONE)
        {
            give_up("another message was taken, of caller", msg[2]);
        }
        int32_t const more = receive_now(msg, &opts);
        if (more != -KOS_EAGAIN)
        {
            give_up("a second message was left behind, rc", more);
        }
        printf("ampstop: node %u took the send node %u left, and no call\n", static_cast<unsigned>(SELF),
               static_cast<unsigned>(victim));
    }

    void expect_refused(uint32_t victim)
    {
        kos_cap_t const ep = crossing(victim);
        kos_monotonic_t const deadlines[] = {KOS_NEVER, KOS_POLL};
        bool const kinds[] = {false, true};
        for (bool const send : kinds)
        {
            for (kos_monotonic_t const until : deadlines)
            {
                int32_t const rc = keep(ep, send, until, 0);
                if (rc != -KOS_EPIPE)
                {
                    give_up("a later call was not refused, rc", rc);
                }
            }
        }
    }

    // A node that runs stops only once this one is parked on it.
    bool never_loaded(uint32_t victim)
    {
        while (get(&g_rows[victim].serving) == 0u)
        {
            if ((get(&g_rows[SELF].told) & (1u << victim)) != 0u)
            {
                return true;
            }
            kos_sleep_for(kos_ns(POLL_NS));
        }
        return false;
    }

    void outlive(uint32_t victim)
    {
        if (never_loaded(victim))
        {
            expect_refused(victim);
            printf("ampstop: node %u was told that node %u was never loaded, and its calls are refused\n",
                   static_cast<unsigned>(SELF), static_cast<unsigned>(victim));
            return;
        }
        // After its first call to keep, the victim answers nobody.
        if (SELF == LAST)
        {
            unsigned char msg[4] = {OP_ECHO, 7, 8, 9};
            int32_t const n = kos_call(crossing(victim), msg, sizeof(msg), sizeof(msg), KOS_NEVER);
            if (n != static_cast<int32_t>(sizeof(msg)) or msg[3] != 9)
            {
                give_up("a running node did not answer, rc", n);
            }
            printf("ampstop: node %u answers node %u\n", static_cast<unsigned>(victim),
                   static_cast<unsigned>(SELF));
        }
        else
        {
            wait_bit(&g_rows[LAST].go, 1u << victim);
        }
        set(&g_rows[SELF].go, get(&g_rows[SELF].go) | (1u << victim));

        uint32_t const* const caller = g_rows[SELF].caller[victim];
        for (uint32_t i = 0; i < CALLERS; i++)
        {
            wait_bit(&caller[i], ENTERED | ENDED);
        }
        wait_bit(&g_rows[SELF].watching, 1u);
        kos_sleep_for(kos_ns(PARK_NS));
        uint32_t const told = get(&g_rows[SELF].told);
        if ((told & (1u << victim)) != 0u)
        {
            give_up("the watcher was told of a stop too early, nodes", told);
        }
        for (uint32_t i = 0; i < CALLERS; i++)
        {
            if (get(&caller[i]) != ENTERED)
            {
                give_up("a caller ended before its node stopped, error", get(&caller[i]) & 0xFFFFu);
            }
        }
        set(&g_rows[SELF].parked, get(&g_rows[SELF].parked) | (1u << victim));

        for (uint32_t i = 0; i < CALLERS; i++)
        {
            wait_bit(&caller[i], ENDED);
            if (get(&caller[i]) != ENDED + KOS_EPIPE)
            {
                give_up("a parked caller ended with error", get(&caller[i]) & 0xFFFFu);
            }
        }
        // Woken with the callers, and above this task as they are.
        if (get(&g_rows[SELF].told) != (told | (1u << victim)))
        {
            give_up("the watcher was not told, nodes", get(&g_rows[SELF].told));
        }
        printf("ampstop: node %u's watcher was told that node %u stopped\n", static_cast<unsigned>(SELF),
               static_cast<unsigned>(victim));
        expect_refused(victim);
        printf("ampstop: node %u outlived node %u: %u parked callers ended, later ones refused\n",
               static_cast<unsigned>(SELF), static_cast<unsigned>(victim), static_cast<unsigned>(CALLERS));
        if (SELF == LAST)
        {
            take_what_is_left(victim);
        }
    }

    void leave_behind()
    {
        set(&g_rows[SELF].go, get(&g_rows[SELF].go) | (1u << LAST));
        uint32_t const* const caller = g_rows[SELF].caller[LAST];
        for (uint32_t i = 0; i < 2u; i++)
        {
            wait_bit(&caller[i], ENTERED | ENDED);
        }
        kos_sleep_for(kos_ns(PARK_NS));
        for (uint32_t i = 0; i < 2u; i++)
        {
            if (get(&caller[i]) != ENTERED)
            {
                give_up("a message was not left behind, error", get(&caller[i]) & 0xFFFFu);
            }
        }
    }

    [[noreturn]] void stop()
    {
        set(&g_rows[SELF].serving, 1u);
        bool kept = false;
        while (true)
        {
            bool parked = true;
            for (uint32_t node = 0; node < NODES; node++)
            {
                if ((node == LAST or node < SELF) and (get(&g_rows[node].parked) & (1u << SELF)) == 0u)
                {
                    parked = false;
                }
            }
            if (parked)
            {
                break;
            }
            if (kept)
            {
                kos_sleep_for(kos_ns(POLL_NS));
                continue;
            }
            unsigned char msg[4];
            kos_reply_recv_opts opts;
            kos_reply_recv_opts_init(&opts, crossing(SELF), 0, KOS_NEVER);
            int32_t const n = kos_reply_recv(KOS_REPLY_NONE, msg, kos_call_lens_pack(0, sizeof(msg)), &opts);
            if (n < 1)
            {
                give_up("a receive failed, rc", n);
            }
            if (opts.info.reply_to == KOS_REPLY_NONE)
            {
                continue;
            }
            // The first call kept is the last message received: the callers behind it stay held in
            // the ring or parked for a slot of it.
            kept = msg[0] == OP_KEEP;
            if (not kept)
            {
                (void)kos_reply(opts.info.reply_to, msg, static_cast<size_t>(n));
            }
        }
        leave_behind();
        // Each end on each side of a pair, over the partitions of two and of three.
        if ((NODES == 2u) == (SELF == 1u))
        {
            kos_panic("ampstop: this node stops");
        }
        (void)kos_shutdown(0, KOS_SHUTDOWN_HALT);
        abort();
    }
}

int main()
{
    g_rows = rows();
    if (g_rows == nullptr)
    {
        give_up("no partition region", 0);
    }
    for (uint32_t victim = next_victim(NODES); victim < NODES; victim = next_victim(victim))
    {
        if (victim == SELF)
        {
            stop();
        }
        outlive(victim);
    }
    printf("ampstop: node %u is the last\n", static_cast<unsigned>(SELF));
    // A node that has said it stopped still looks for one that runs before it halts its core. Late, it
    // would find none and end the emulator too, and the last status written is the one that counts.
    kos_sleep_for(kos_ns(SETTLE_NS));
    (void)kos_shutdown(LAST_STATUS + static_cast<int>(SELF), KOS_SHUTDOWN_HALT);
    return 1;
}
