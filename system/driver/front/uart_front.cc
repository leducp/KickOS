// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The opens of <kickos/driver/uart.h>, over the image's one engine (uart_engine.h). The build states
// KICKOS_CHIP_NAMESPACE, the namespace the chip's generated <board_devices.h> opens.

#include <kickos/driver/uart.h>

#include <kickos/driver/uart_calls.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "class_name.h"
#include "uart_engine.h"

#include <stdint.h>

namespace
{
    namespace engine = kickos::uart::engine;

    // Not every controller has an interrupt for a shifter that empties, so none is waited for: the engine is
    // asked once a character.
    int32_t flush(struct kos_uart* u, kos_monotonic_t until)
    {
        kos_duration_t const step = kickos::driver::front::uart_char_time(1u, u->baud);
        while (not engine::drained(u))
        {
            if (until.ns <= KOS_POLL.ns)
            {
                return -KOS_EAGAIN;
            }
            kos_monotonic_t const now = kos_monotonic_now();
            if (until.ns <= now.ns)
            {
                return -KOS_ETIMEDOUT;
            }
            kos_monotonic_t wake = kos_after(now, step);
            if (until.ns < wake.ns)
            {
                wake = until;
            }
            kos_sleep_until(wake);
        }
        return 0;
    }

    int32_t read(struct kos_uart* u, unsigned char* dst, uint32_t n, kos_monotonic_t)
    {
        return engine::read(u, dst, n);
    }

    int32_t write(struct kos_uart* u, unsigned char const* src, uint32_t n, kos_monotonic_t)
    {
        return engine::write(u, src, n);
    }

    constexpr struct kos_uart_calls ENGINE = {
        .piece = UINT32_MAX,
        .read = read,
        .write = write,
        .flush = flush,
        .close = engine::close,
    };

    // What an engine counts in for a caller that wants no counters. Nothing reads it.
    struct kos_uart_stats uncounted = {};
}

extern "C"
{

int32_t kos_uart_open(struct kos_uart* u, char const* name, struct kos_uart_config const* cfg)
{
    if (u == nullptr or name == nullptr or cfg == nullptr)
    {
        return -KOS_EINVAL;
    }
    *u = {};
    int32_t const bad = kos_uart_cfg_check(cfg);
    if (bad != 0)
    {
        return bad;
    }
    kickos::driver::front::Named uart;
    int32_t const found = kickos::driver::front::resolve("/dev/uart", name, &uart);
    if (found != 0)
    {
        return found;
    }
    return kos_uart_open_window(u, uart.window, name, cfg);
}

int32_t kos_uart_open_window(struct kos_uart* u, uint32_t window, char const* device,
                             struct kos_uart_config const* cfg)
{
    if (u == nullptr or cfg == nullptr)
    {
        return -KOS_EINVAL;
    }
    struct kos_uart_config counted;
    if (cfg->stats == nullptr)
    {
        counted = *cfg;
        counted.stats = &uncounted;
        cfg = &counted;
    }
    *u = {};
    int32_t const bad = kos_uart_cfg_check(cfg);
    if (bad != 0)
    {
        return bad;
    }
    struct kos_event event;
    int32_t const armed = kickos::driver::front::event_arm(cfg->event, device, &event);
    if (armed != 0)
    {
        return armed;
    }
    int32_t const rate = engine::open_window(u, window, device, cfg);
    if (rate < 0)
    {
        return rate;
    }
    u->baud = static_cast<uint32_t>(rate);
    u->event = event;
    u->calls = &ENGINE;
    return 0;
}

}
