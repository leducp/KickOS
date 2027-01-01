// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The calls of <kickos/driver/spi.h> on an open bus. A TU of its own, so that a program carries an
// engine or the messages to a service only where it names the open or the connect that stores them.

#include <kickos/driver/spi_calls.h>

#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/request.h> // kos_deadline_too_far

namespace
{
    // kos_spi_bus.held_rc while a transfer runs. A thread that ends there leaves it.
    constexpr int32_t TRANSFER_RUNS = 1;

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

    bool passed(kos_monotonic_t until)
    {
        return until.ns != KOS_NEVER.ns and until.ns <= kos_monotonic_now().ns;
    }
}

extern "C"
{

int32_t kos_spi_cs_find(struct kos_spi_bus const* b, char const* name, uint8_t* cs)
{
    if (cs == nullptr)
    {
        return -KOS_EINVAL;
    }
    *cs = KOS_SPI_CS_NONE;
    if (b == nullptr or name == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (b->calls == nullptr)
    {
        return -KOS_EBADF;
    }
    if (b->held != nullptr)
    {
        return -KOS_EBUSY;
    }
    return b->calls->cs_find(b, name, cs);
}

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

int32_t kos_spi_transfer(struct kos_spi_device* d, void const* tx, void* rx, uint32_t len,
                         kos_monotonic_t until)
{
    struct kos_spi_bus* b = nullptr;
    int32_t rc = open_bus(d, &b);
    if (rc != 0)
    {
        return rc;
    }
    if ((tx == nullptr and rx == nullptr) or len == 0u)
    {
        return -KOS_EINVAL;
    }
    if (b->calls->served and len > static_cast<uint32_t>(KOS_SPI_SERVED_LEN_MAX))
    {
        return -KOS_EMSGSIZE;
    }
    bool const held = b->held != nullptr;
    if (held)
    {
        if (b->held != d)
        {
            return -KOS_EBUSY;
        }
        if (b->held_rc == TRANSFER_RUNS)
        {
            return -KOS_ECANCELED;
        }
        if (b->held_rc != 0)
        {
            return b->held_rc;
        }
        if (b->held_until.ns < until.ns)
        {
            until = b->held_until;
        }
        b->held_rc = TRANSFER_RUNS;
    }
    else if (b->calls->served and kos_deadline_too_far(until, KOS_SPI_SERVED_DEADLINE_MAX_MS) != 0) // the begin checked a transaction's
    {
        return -KOS_EINVAL;
    }
    if (passed(until))
    {
        rc = -KOS_ETIMEDOUT;
        if (held)
        {
            (void)b->calls->end(d, b->held_until);
        }
    }
    else
    {
        rc = b->calls->transfer(d, static_cast<unsigned char const*>(tx), static_cast<unsigned char*>(rx), len, until);
    }
    if (held)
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
    if (b->calls->served and kos_deadline_too_far(until, KOS_SPI_SERVED_DEADLINE_MAX_MS) != 0)
    {
        return -KOS_EINVAL;
    }
    if (passed(until))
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
    b->held = nullptr; // ahead of the release: a thread may end between the two
    if (rc == TRANSFER_RUNS)
    {
        (void)b->calls->end(d, b->held_until);
        return -KOS_ECANCELED;
    }
    if (rc == 0)
    {
        rc = b->calls->end(d, b->held_until);
    }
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
