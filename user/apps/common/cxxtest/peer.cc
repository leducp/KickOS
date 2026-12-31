// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// cxxtest's peer, a program of its own: its constructors ran in its image before main, and a
// throw unwinds on its own stack; with the argument `window`, a std::thread reaches the task's
// memory window. The exit status is the verdict.

#include <stdexcept>
#include <thread>

#include <string.h>

#include <kickos/kos.h>
#include <kickos/sys.h>

#include "peer.h"

namespace
{
    // Read through a volatile, so the word is constructed at the program's startup.
    volatile int g_ctor_seed = 41;
    int const g_ctor_word = g_ctor_seed + 1;

    struct PeerError : std::runtime_error
    {
        explicit PeerError(int code)
            : std::runtime_error("peer error")
            , code_(code)
        {
        }
        int code_;
    };

    // Static: a thread's stack is its own.
    kos_window g_seen = {};

    // A std::thread is passed no right: it finds the window by its place, as this thread does.
    int window_check()
    {
        kos_window mine = {};
        if (kos_window_get(0, &mine) != 0)
        {
            return CXXTEST_PEER_WINDOW_BAD;
        }
        std::thread worker(
            []
            {
                if (kos_window_get(0, &g_seen) == 0)
                {
                    *static_cast<unsigned char volatile*>(g_seen.address) = CXXTEST_WINDOW_BYTE;
                }
            });
        worker.join();
        if (g_seen.address != mine.address or g_seen.size != mine.size
            or *static_cast<unsigned char volatile*>(mine.address) != CXXTEST_WINDOW_BYTE)
        {
            return CXXTEST_PEER_WINDOW_BAD;
        }
        return 0;
    }
}

int main(int argc, char** argv)
{
    int status = 0;
    if (g_ctor_word != 42)
    {
        status |= CXXTEST_PEER_CTOR_BAD;
    }
    if (argc > 1 and strcmp(argv[1], "window") == 0)
    {
        return status | window_check();
    }
    // Any other argument asks for the constructor check alone, which fits the least stack.
    if (argc > 1)
    {
        return status;
    }
    int caught = 0;
    try
    {
        throw PeerError(7);
    }
    catch (PeerError const& e)
    {
        caught = e.code_;
    }
    if (caught != 7)
    {
        status |= CXXTEST_PEER_CAUGHT_BAD;
    }
    return status;
}
