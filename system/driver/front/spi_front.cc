// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI class <kickos/driver/spi.h>: each call goes to the image's one engine (spi_engine.h) for a bus
// the task holds itself, and to its service (spi_proxy.h) for one another task serves. The build states
// KICKOS_CHIP_NAMESPACE, the namespace the chip's generated <board_devices.h> opens.

#include <kickos/driver/spi.h>

#include <kickos/sys.h> // kos_grant_endpoint
#include <kickos/sys/errno.h>
#include <kickos/sys/table.h> // KOS_TABLE_NONE

#include "class_name.h"
#include "spi_engine.h"
#include "spi_proxy.h"

#include <stdint.h>

namespace
{
    namespace engine = kickos::spi::engine;
    namespace proxy = kickos::spi::proxy;

    bool served(struct kos_spi_bus const* b)
    {
        return b != nullptr and b->ep != 0u and b->ep != KOS_CAP_NONE;
    }

    void close_handle(struct kos_spi_bus* b)
    {
        *b = {};
        b->window = KOS_TABLE_NONE;
        b->ep = KOS_CAP_NONE;
    }
}

extern "C"
{

int32_t kos_spi_bus_open(struct kos_spi_bus* b, char const* name, struct kos_spi_bus_config const* cfg)
{
    if (b == nullptr or name == nullptr or cfg == nullptr)
    {
        return -KOS_EINVAL;
    }
    close_handle(b);
    // The window first: kos_grant_endpoint also answers for an endpoint this task serves.
    kickos::driver::front::Named bus;
    int32_t const found = kickos::driver::front::resolve("/dev/spi", name, &bus);
    if (found == 0)
    {
        return engine::bus_open_window(b, bus.window, bus.device, cfg);
    }
    kos_cap_t const ep = kos_grant_endpoint(name);
    if (ep == KOS_CAP_NONE)
    {
        return found;
    }
    b->ep = ep;
    return 0;
}

int32_t kos_spi_bus_open_window(struct kos_spi_bus* b, uint32_t window, char const* device,
                                struct kos_spi_bus_config const* cfg)
{
    return engine::bus_open_window(b, window, device, cfg);
}

int32_t kos_spi_device_open(struct kos_spi_device* d, struct kos_spi_bus* b,
                            struct kos_spi_device_config const* cfg)
{
    if (served(b))
    {
        return proxy::device_open(d, b, cfg);
    }
    return engine::device_open(d, b, cfg);
}

int32_t kos_spi_transfer(struct kos_spi_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                         unsigned char* buf, uint32_t len)
{
    if (served(d->bus))
    {
        return proxy::transfer(d, seg, nseg, buf, len);
    }
    return engine::transfer(d, seg, nseg, buf, len);
}

int32_t kos_spi_bus_close(struct kos_spi_bus* b)
{
    if (served(b))
    {
        close_handle(b);
        return 0;
    }
    return engine::bus_close(b);
}

}
