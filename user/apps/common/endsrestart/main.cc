// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Faults in its first two lives and returns 0 in its third, which ends the system: the image's exit
// status is the verdict, a fault's where the system ended at one.

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <stdint.h>

int main(int, char**)
{
    constexpr uint32_t FAULTS = 2;
    auto const lives = static_cast<uint32_t volatile*>(kos_grant_mem("/shm/lives").addr);
    if (lives == nullptr)
    {
        return 1;
    }
    uint32_t const past = *lives;
    if (past < FAULTS)
    {
        *lives = past + 1u;
        kos::print("[endsrestart] faults\n");
        __builtin_trap();
    }
    kos::print("[endsrestart] done\n");
    return 0;
}
