// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The calls of <kickos/driver/uart.h> on an open handle. A TU of its own, so that a program carries an
// engine or the messages to a service only where it names the open or the connect that stores them.

#include <kickos/driver/uart_calls.h>

#include <kickos/sys/errno.h>

extern "C"
{

int32_t kos_uart_read(struct kos_uart* u, unsigned char* dst, uint32_t n)
{
    if (u == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (u->calls == nullptr)
    {
        return -KOS_EBADF;
    }
    return u->calls->read(u, dst, n);
}

int32_t kos_uart_write(struct kos_uart* u, unsigned char const* src, uint32_t n)
{
    if (u == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (u->calls == nullptr)
    {
        return -KOS_EBADF;
    }
    int32_t const took = u->calls->write(u, src, n);
    if (took == 0 and n != 0u)
    {
        return -KOS_EAGAIN;
    }
    return took;
}

int32_t kos_uart_flush(struct kos_uart* u)
{
    if (u == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (u->calls == nullptr)
    {
        return -KOS_EBADF;
    }
    return u->calls->flush(u);
}

int32_t kos_uart_drained(struct kos_uart* u)
{
    if (u == nullptr)
    {
        return -KOS_EINVAL;
    }
    if (u->calls == nullptr)
    {
        return -KOS_EBADF;
    }
    return u->calls->drained(u);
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
