// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The init's `holder` and main's `borrower`: muxes its pin, tells main the answer and
// ends once main replies.

#include <kickos/apps/given.h>
#include <kickos/chip_limits.h>
#include <kickos/kos.h>
#include <kickos/sys.h>

#include <string.h>

int main(int, char** argv)
{
    kos_pin_t pin = KICKOS_PIN_GPIO0;
    kos_cap_t turn = KOS_SPAWN_DELEGATED_CAP0;
    if (argv[0] != nullptr and strcmp(argv[0], "borrower") == 0)
    {
        pin = KICKOS_PIN_GPIO1;
    }
    else
    {
        turn = kickos::apps::endpoint("/svc/turn");
    }
    int rc = kos_pinmux_set(pin, 0u);
    (void)kos_call(turn, &rc, sizeof(rc), sizeof(rc), KOS_NEVER);
    kos_thread_exit(1);
}
