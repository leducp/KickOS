// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The calls of <kickos/driver/uart.h> on an open handle. A TU of its own, so that a program carries an
// engine or the messages to a service only where it names the open or the connect that stores them.

#include <kickos/driver/uart_calls.h>

#include <kickos/sys.h>
#include <kickos/sys/errno.h>

namespace
{
    bool polls(kos_monotonic_t until)
    {
        return until.ns <= KOS_POLL.ns;
    }

    bool passed(kos_monotonic_t until)
    {
        return until.ns <= kos_monotonic_now().ns;
    }

    // Returns 0 for another try. The clock is read each time: the event is of both directions, so what the caller
    // does not serve may raise it again and again.
    int32_t wait_event(struct kos_uart const* u, kos_monotonic_t until)
    {
        if (passed(until))
        {
            return -KOS_ETIMEDOUT;
        }
        return kos_event_wait(u->event, until, nullptr);
    }

    // 0, or why the handle cannot do a call under `until`.
    int32_t refusal(struct kos_uart const* u, kos_monotonic_t until)
    {
        if (u == nullptr)
        {
            return -KOS_EINVAL;
        }
        if (u->calls == nullptr)
        {
            return -KOS_EBADF;
        }
        if (not polls(until) and u->event.bits == 0u)
        {
            return -KOS_ENOTSUP;
        }
        return 0;
    }

    uint32_t piece_of(struct kos_uart const* u, uint32_t left)
    {
        if (left > u->calls->piece)
        {
            return u->calls->piece;
        }
        return left;
    }

    // What a call returns that moved `done` bytes before `rc`.
    int32_t count_or(uint32_t done, int32_t rc)
    {
        if (done == 0u)
        {
            return rc;
        }
        return static_cast<int32_t>(done);
    }
}

extern "C"
{

int32_t kos_uart_read(struct kos_uart* u, unsigned char* dst, uint32_t n, kos_monotonic_t until)
{
    int32_t rc = refusal(u, until);
    if (rc != 0)
    {
        return rc;
    }
    uint32_t done = 0u;
    while (done < n)
    {
        uint32_t const ask = piece_of(u, n - done);
        rc = u->calls->read(u, dst + done, ask, until);
        if (rc > 0)
        {
            done += static_cast<uint32_t>(rc);
        }
        if (rc == static_cast<int32_t>(ask))
        {
            continue;
        }
        if (done != 0u or polls(until))
        {
            break;
        }
        if (rc == -KOS_EAGAIN)
        {
            // A short write left the transmit interrupt of an own UART armed, which would end every wait at once.
            (void)u->calls->write(u, dst, 0u, KOS_POLL);
            rc = wait_event(u, until);
        }
        else if (rc == 0 and passed(until)) // every word it took was dropped, and there may be more
        {
            rc = -KOS_ETIMEDOUT;
        }
        if (rc != 0)
        {
            break;
        }
    }
    return count_or(done, rc);
}

int32_t kos_uart_write(struct kos_uart* u, unsigned char const* src, uint32_t n, kos_monotonic_t until)
{
    int32_t rc = refusal(u, until);
    if (rc != 0)
    {
        return rc;
    }
    if (n == 0u)
    {
        return u->calls->write(u, src, 0u, until);
    }
    uint32_t done = 0u;
    while (done < n)
    {
        uint32_t const ask = piece_of(u, n - done);
        rc = u->calls->write(u, src + done, ask, until);
        if (rc > 0)
        {
            done += static_cast<uint32_t>(rc);
        }
        if (rc == static_cast<int32_t>(ask))
        {
            continue;
        }
        if (rc >= 0)
        {
            rc = -KOS_EAGAIN;
        }
        if (polls(until))
        {
            break;
        }
        // A refusal ends it, one that came after some bytes too: a service that died may have sent the last piece.
        if (rc == -KOS_EAGAIN)
        {
            rc = wait_event(u, until);
        }
        if (rc != 0)
        {
            // Disarms the transmit interrupt of an own UART, which nobody waits for any more.
            (void)u->calls->write(u, src, 0u, KOS_POLL);
            break;
        }
    }
    return count_or(done, rc);
}

int32_t kos_uart_flush(struct kos_uart* u, kos_monotonic_t until)
{
    if (u == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (u->calls == nullptr)
    {
        return -KOS_EBADF;
    }
    return u->calls->flush(u, until);
}

int32_t kos_uart_close(struct kos_uart* u)
{
    if (u == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (u->calls == nullptr)
    {
        return 0;
    }
    int32_t const rc = u->calls->close(u);
    if (rc == 0)
    {
        *u = {};
    }
    return rc;
}

}
