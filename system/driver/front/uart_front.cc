// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The UART class <kickos/driver/uart.h>: each call goes to the image's one engine (uart_engine.h)
// for a UART the task holds itself, and to its service (uart_proxy.h) for one another task serves.
// The build states KICKOS_CHIP_NAMESPACE, the namespace the chip's generated <board_devices.h> opens.

#include <kickos/driver/uart.h>

#include <kickos/sys.h> // kos_grant_endpoint
#include <kickos/sys/errno.h>

#include "class_name.h"
#include "uart_engine.h"
#include "uart_proxy.h"

#include <stdint.h>

namespace
{
    namespace engine = kickos::uart::engine;
    namespace proxy = kickos::uart::proxy;

    bool served(struct kos_uart const* u)
    {
        return u->ep != 0u and u->ep != KOS_CAP_NONE;
    }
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
    // The window first: kos_grant_endpoint also answers for an endpoint this task serves.
    kickos::driver::front::Named uart;
    int32_t const found = kickos::driver::front::resolve("/dev/uart", name, &uart);
    if (found == 0)
    {
        return engine::open_window(u, uart.window, name, cfg);
    }
    kos_cap_t const ep = kos_grant_endpoint(name);
    if (ep == KOS_CAP_NONE)
    {
        return found;
    }
    return proxy::open(u, ep, cfg);
}

int32_t kos_uart_open_window(struct kos_uart* u, uint32_t window, char const* device,
                             struct kos_uart_config const* cfg)
{
    return engine::open_window(u, window, device, cfg);
}

int32_t kos_uart_read(struct kos_uart* u, unsigned char* dst, uint32_t n)
{
    if (served(u))
    {
        return proxy::read(u, dst, n);
    }
    return static_cast<int32_t>(engine::read(u, dst, n));
}

int32_t kos_uart_write(struct kos_uart* u, unsigned char const* src, uint32_t n)
{
    if (served(u))
    {
        return proxy::write(u, src, n);
    }
    return static_cast<int32_t>(engine::write(u, src, n));
}

int32_t kos_uart_flush(struct kos_uart* u)
{
    if (served(u))
    {
        return proxy::flush(u);
    }
    return engine::flush(u);
}

int32_t kos_uart_drained(struct kos_uart* u)
{
    if (served(u))
    {
        return proxy::drained(u);
    }
    return engine::drained(u);
}

int32_t kos_uart_close(struct kos_uart* u)
{
    if (served(u))
    {
        *u = {};
        return 0;
    }
    return engine::close(u);
}

}
