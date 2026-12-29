// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The calls of <kickos/driver/spi.h> on an open bus. A TU of its own, so that a program carries an
// engine or the messages to a service only where it names the open or the connect that stores them.

#include <kickos/driver/spi_calls.h>

#include <kickos/sys/errno.h>

extern "C"
{

int32_t kos_spi_device_open(struct kos_spi_device* d, struct kos_spi_bus* b,
                            struct kos_spi_device_config const* cfg)
{
    if (d == nullptr or cfg == nullptr or b == nullptr or b->calls == nullptr)
    {
        return -KOS_EINVAL;
    }
    return b->calls->device_open(d, b, cfg);
}

int32_t kos_spi_transfer(struct kos_spi_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                         unsigned char* buf, uint32_t len)
{
    if (d->bus == nullptr or d->bus->calls == nullptr)
    {
        return -KOS_EINVAL;
    }
    return d->bus->calls->transfer(d, seg, nseg, buf, len);
}

int32_t kos_spi_bus_close(struct kos_spi_bus* b)
{
    if (b->calls == nullptr)
    {
        return 0;
    }
    int32_t const rc = b->calls->bus_close(b);
    if (rc == 0)
    {
        *b = {};
    }
    return rc;
}

}
