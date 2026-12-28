// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What every engine of <kickos/driver/uart.h> does the same way.

#ifndef KICKOS_SYSTEM_DRIVER_FRONT_UART_ENGINE_H
#define KICKOS_SYSTEM_DRIVER_FRONT_UART_ENGINE_H

#include <kickos/driver/uart.h>
#include <kickos/driver/window.h>

#include <kickos/poll_bound.h> // KICKOS_POLL_SPIN_MAX
#include <kickos/sys.h>        // kos_periph_enable
#include <kickos/sys/errno.h>

#include <stdint.h>

namespace kickos::driver::front
{
    // The start of a kos_uart_open_window: `u` closed, the config checked, the window found.
    // 0 with `*found` naming the channel, for the engine to copy into `u` once it accepted the
    // open, or the refusal.
    inline int32_t uart_open_begin(struct kos_uart* u, uint32_t window,
                                   struct kos_uart_config const* cfg, struct kos_uart* found)
    {
        u->regs = 0u;
        int32_t const bad = kos_uart_cfg_check(cfg);
        if (bad != 0)
        {
            return bad;
        }
        *found = {kos_device_window_regs(window), static_cast<uint16_t>(window), cfg->stats};
        if (found->regs == 0u)
        {
            return -KOS_EBADF;
        }
        return 0;
    }

    // Turns the channel's block on, for a chip whose kos_periph_enable answers -KOS_EBUSY for the
    // console's block alone: the boot started that one, and its driver opens it running.
    inline int32_t uart_block_on(uint32_t window)
    {
        int32_t const enabled = kos_periph_enable(window);
        if (enabled == -KOS_EBUSY)
        {
            return 0;
        }
        return enabled;
    }

    // kos_uart_flush by polling, KICKOS_POLL_SPIN_MAX tests at most.
    inline int32_t uart_flush_spin(struct kos_uart* u)
    {
        for (uint32_t i = 0; i < KICKOS_POLL_SPIN_MAX; i++)
        {
            if (kos_uart_drained(u) == 0)
            {
                return 0;
            }
        }
        return -KOS_EBUSY;
    }
}

#endif
