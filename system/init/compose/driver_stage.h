// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a packaged driver starts with, made from its table record by whoever starts it: the init
// for a task of its own, the entry thread of the task it runs in otherwise.

#ifndef KICKOS_SYSTEM_INIT_COMPOSE_DRIVER_STAGE_H
#define KICKOS_SYSTEM_INIT_COMPOSE_DRIVER_STAGE_H

#include <kickos/board_config.h> // KICKOS_MAX_SPAWN_GRANTS, KICKOS_MAX_THREAD_WINDOWS
#include <kickos/sys.h>
#include <kickos/sys/table.h>

#include <stdint.h>

namespace kickos::driver_stage
{
    struct Stage
    {
        kos_cap_t at[KICKOS_MAX_SPAWN_GRANTS]; // by place in the layout its grants state
        kos_cap_t ep;                          // the caller's own
        kos_cap_t hold;                        // the caller's own, a bus service's, or KOS_CAP_NONE
        kos_cap_t note;
        kos_window windows[KICKOS_MAX_THREAD_WINDOWS];
        uint8_t window_count;
        // A line another holder has, left for take_line, and the bit it raises.
        kos_table_grant const* held;
        uint32_t held_bit;
        char const* step; // the last kernel call made
    };

    // An empty stage, which take_watcher and stage fill, in that order: admission counts the signals held
    // while each line is bound.
    void clear(Stage* st);

    // Makes the notification and its doorbell, claims each line and binds it to its bit, and lists
    // the windows of the `count` grants at `grants`, the driver serving `ep` and `hold`: 0, or the refusal of
    // `step`. With `console` the first line answered -KOS_EBUSY is left in `held`: the kernel holds
    // one line of its console until it is handed over. The caller unstages *st whatever the
    // answer.
    int stage(kos_table_grant const* grants, uint16_t count, kos_cap_t ep, kos_cap_t hold, bool console,
              Stage* st);

    // Claims line grant `g`, raising bit `bit` of the stage's notification.
    int take_line(kos_table_grant const& g, uint32_t bit, Stage* st);

    // Mints watcher grant `g`'s signal from `events`, its watcher's notification.
    int take_watcher(kos_table_grant const& g, kos_cap_t events, Stage* st);

    // Closes what the stage made, the driver holding its own copies. `ep` and `hold` stay the caller's.
    void unstage(Stage const& st);
}

#endif
