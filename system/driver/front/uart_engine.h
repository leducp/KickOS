// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The image's one UART engine, and what every engine does the same way. Each function owes what
// <kickos/driver/uart.h> states of the kos_uart_* call of its name on an own UART, and all but the open
// are reached with an open handle alone (<kickos/driver/uart_calls.h>). open_window answers the rate, for the front
// to keep. A read ends in read_count, and a write answers how many bytes it took, 0 included.

#ifndef KICKOS_SYSTEM_DRIVER_FRONT_UART_ENGINE_H
#define KICKOS_SYSTEM_DRIVER_FRONT_UART_ENGINE_H

#include <kickos/driver/uart.h>
#include <kickos/driver/window.h>

#include <kickos/poll_bound.h> // KICKOS_POLL_SPIN_MAX
#include <kickos/sys.h>        // kos_periph_enable, kos_sleep_for
#include <kickos/sys/errno.h>

#include <stdint.h>

namespace kickos::uart::engine
{
    int32_t open_window(struct kos_uart* u, uint32_t window, char const* device, struct kos_uart_config const* cfg);
    int32_t read(struct kos_uart* u, unsigned char* dst, uint32_t n);
    int32_t write(struct kos_uart* u, unsigned char const* src, uint32_t n);
    int32_t flush(struct kos_uart* u);
    int32_t drained(struct kos_uart* u);
    int32_t close(struct kos_uart* u);
}

namespace kickos::driver::front
{
    // What a read of `n` answers that delivered `got` and found the receiver empty, or not, before its n-th word.
    inline int32_t read_count(uint32_t got, bool empty)
    {
        if (got == 0u and empty)
        {
            return -KOS_EAGAIN;
        }
        return static_cast<int32_t>(got);
    }

    // The start of an engine's open_window, whose `cfg` is checked and whose cfg->stats is never null:
    // `u` closed, the window found.
    // 0 with `*found` naming the channel, for the engine to copy into `u` once it accepted the
    // open, or the refusal.
    inline int32_t uart_open_begin(struct kos_uart* u, uint32_t window,
                                   struct kos_uart_config const* cfg, struct kos_uart* found)
    {
        *u = {};
        *found = {};
        found->regs = kos_device_window_regs(window);
        found->window = static_cast<uint16_t>(window);
        found->stats = cfg->stats;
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

    // An engine's flush by polling, KICKOS_POLL_SPIN_MAX tests at most.
    inline int32_t uart_flush_spin(struct kos_uart* u)
    {
        for (uint32_t i = 0; i < KICKOS_POLL_SPIN_MAX; i++)
        {
            if (kickos::uart::engine::drained(u) == 0)
            {
                return 0;
            }
        }
        return -KOS_EBUSY;
    }

    // One character of the longest frame the class opens (start, 8 data, parity, 2 stop), rounded
    // up, on a generator that takes `bit_clocks` periods of a `hz` clock for each bit.
    inline kos_duration_t uart_char_time(uint64_t bit_clocks, uint64_t hz)
    {
        return kos_ns(static_cast<int64_t>((12u * bit_clocks * 1000000000ull + hz - 1u) / hz));
    }

    // An engine's flush for a part that raises nothing when its shifter empties: test, then sleep
    // one `step` and test again, `sleeps` times at most.
    inline int32_t uart_flush_timed(struct kos_uart* u, kos_duration_t step, uint32_t sleeps)
    {
        if (kickos::uart::engine::drained(u) == 0)
        {
            return 0;
        }
        for (uint32_t i = 0; i < sleeps; i++)
        {
            kos_sleep_for(step);
            if (kickos::uart::engine::drained(u) == 0)
            {
                return 0;
            }
        }
        return -KOS_EBUSY;
    }
}

#endif
