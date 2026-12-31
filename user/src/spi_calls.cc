// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The calls of <kickos/driver/spi.h> on an open bus. A TU of its own, so that a program carries an
// engine or the messages to a service only where it names the open or the connect that stores them.

#include <kickos/driver/spi_calls.h>

#include <kickos/sys.h>
#include <kickos/sys/errno.h>

namespace
{
    // 0 with the open bus of `d` in `b`, or the refusal.
    int32_t open_bus(struct kos_spi_device const* d, struct kos_spi_bus** b)
    {
        if (d == nullptr)
        {
            return -KOS_EINVAL;
        }
        if (d->bus == nullptr or d->bus->calls == nullptr)
        {
            return -KOS_EBADF;
        }
        *b = d->bus;
        return 0;
    }
}

extern "C"
{

int32_t kos_spi_device_open(struct kos_spi_device* d, struct kos_spi_bus* b,
                            struct kos_spi_device_config const* cfg)
{
    if (d == nullptr or b == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (b->calls == nullptr)
    {
        return -KOS_EBADF;
    }
    if (cfg == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (b->held != nullptr)
    {
        return -KOS_EBUSY;
    }
    int32_t const rate = b->calls->device_open(d, b, cfg);
    if (rate < 0)
    {
        return rate;
    }
    return 0;
}

int32_t kos_spi_transfer(struct kos_spi_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                         unsigned char* buf, uint32_t len)
{
    struct kos_spi_bus* b = nullptr;
    int32_t rc = open_bus(d, &b);
    if (rc != 0)
    {
        return rc;
    }
    if (buf == nullptr)
    {
        return -KOS_EINVAL;
    }
    rc = kos_spi_seg_check(seg, nseg, len);
    if (rc != 0)
    {
        return rc;
    }
    if (b->held == nullptr)
    {
        return b->calls->transfer(d, seg, nseg, buf, len);
    }
    if (b->held != d)
    {
        return -KOS_EBUSY;
    }
    if (b->held_rc != 0)
    {
        return b->held_rc;
    }
    if (b->held_until.ns <= kos_monotonic_now().ns)
    {
        (void)b->calls->end(d, b->held_until);
        b->held_rc = -KOS_ETIMEDOUT;
        return b->held_rc;
    }
    rc = b->calls->transfer(d, seg, nseg, buf, len);
    if (rc < 0)
    {
        b->held_rc = rc;
    }
    return rc;
}

int32_t kos_spi_begin(struct kos_spi_device* d, kos_monotonic_t until)
{
    struct kos_spi_bus* b = nullptr;
    int32_t rc = open_bus(d, &b);
    if (rc != 0)
    {
        return rc;
    }
    if (b->held != nullptr)
    {
        return -KOS_EDEADLK;
    }
    kos_monotonic_t const now = kos_monotonic_now();
    if (until.ns > now.ns + static_cast<int64_t>(KOS_SPI_DEADLINE_MAX_MS) * 1000000)
    {
        return -KOS_EINVAL;
    }
    if (until.ns <= now.ns)
    {
        return -KOS_ETIMEDOUT;
    }
    rc = b->calls->begin(d, until);
    if (rc != 0)
    {
        return rc;
    }
    b->held = d;
    b->held_until = until;
    b->held_rc = 0;
    return 0;
}

int32_t kos_spi_end(struct kos_spi_device* d)
{
    struct kos_spi_bus* b = nullptr;
    int32_t rc = open_bus(d, &b);
    if (rc != 0)
    {
        return rc;
    }
    if (b->held != d)
    {
        return -KOS_EPERM;
    }
    rc = b->held_rc;
    if (rc == 0)
    {
        rc = b->calls->end(d, b->held_until);
    }
    b->held = nullptr;
    return rc;
}

int32_t kos_spi_bus_close(struct kos_spi_bus* b)
{
    if (b == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (b->calls == nullptr)
    {
        return 0;
    }
    if (b->held != nullptr)
    {
        return -KOS_EBUSY;
    }
    int32_t const rc = b->calls->bus_close(b);
    if (rc == 0)
    {
        *b = {};
    }
    return rc;
}

}
