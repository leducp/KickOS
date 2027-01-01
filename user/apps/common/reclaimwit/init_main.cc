// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The init arm's main: it takes what the init sends and never ends by itself.

#include <kickos/kos.h>
#include <kickos/sys.h>

int main(int, char**)
{
    char byte = 0;
    struct kos_recv r = {};
    r.until = KOS_NEVER;
    r.ep = KOS_SPAWN_DELEGATED_CAP0;
    while (true)
    {
        (void)kos_recv(&byte, sizeof(byte), &r);
    }
}
