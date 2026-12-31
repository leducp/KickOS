// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One life: it switches its I2C controller on, notes what is in it, leaves a mark there and crashes.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>

#include "shared.h"

#include <stdint.h>

int main(int, char** argv)
{
    using namespace duoswitch;
    Lives* const lives = kickos::apps::memory<Lives>("/shm/lives");
    kos_window const window = kickos::apps::device(argv[1]);
    uint32_t volatile* const sar
        = reinterpret_cast<uint32_t volatile*>(static_cast<uint8_t*>(window.address) + IC_SAR);
    uint32_t const life = lives->over;
    while (lives->wanted <= life)
    {
        kos_sleep_for(kos_ms(1));
    }
    if (life >= LIVES or kos_periph_enable(window.place) != 0)
    {
        return 1;
    }
    lives->found[life] = *sar;
    *sar = LEFT;
    lives->left[life] = *sar;
    lives->over = life + 1u;
    __builtin_trap();
}
