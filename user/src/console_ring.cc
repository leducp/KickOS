// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The contract of each function is stated at its declaration in <kickos/sys/console_ring.h>.

#include <kickos/sys/console_ring.h>

#include <kickos/sys/bytes.h> // mem_copy
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>

namespace kickos::console
{

uint32_t op_right(uint8_t op)
{
    switch (op)
    {
    case KOS_UART_READ:
    {
        return KOS_RIGHT_READ;
    }
    case KOS_UART_SET_MODE:
    {
        return KOS_RIGHT_CONTROL;
    }
    case KOS_UART_WRITE:
    case KOS_UART_STATS:
    case KOS_UART_DRAIN:
    {
        return KOS_RIGHT_WRITE;
    }
    default:
    {
        return KOS_RIGHT_NONE;
    }
    }
}

int32_t mode_apply(Atomic<uint32_t, Order::RELAXED>* mode, uint32_t flags, uint32_t required)
{
    if ((flags & ~static_cast<uint32_t>(KOS_CONSOLE_MODE_MASK)) != 0u)
    {
        return -KOS_EINVAL;
    }
    if ((flags & required) != required)
    {
        return -KOS_ENOTSUP;
    }
    *mode = flags;
    return 0;
}

// The struct IS the wire image: same order, same width, no padding, so unpack is one copy.
constexpr uint32_t KOS_UART_STATS_WORDS = 10;
static_assert(KOS_UART_STATS_WORDS * sizeof(uint32_t) == sizeof(struct kos_uart_stats),
              "kos_uart_stats gained or lost a field; pack and unpack must follow");

void stats_pack(uint8_t* wire, struct kos_uart_stats const* live, uint32_t badge)
{
    uint32_t f[KOS_UART_STATS_WORDS] = {};
    uint32_t const measured = kos_counter_load(&live->measured);
    f[0] = kos_counter_load(&live->tx_bytes);
    f[2] = kos_counter_load(&live->tx_dropped);
    f[9] = measured & (KOS_UART_STAT_TX_BYTES | KOS_UART_STAT_TX_DROPPED);
    if (kos_badge_grants(badge, KOS_RIGHT_READ))
    {
        f[1] = kos_counter_load(&live->rx_bytes);
        f[3] = kos_counter_load(&live->rx_dropped);
        f[4] = kos_counter_load(&live->rx_framing);
        f[5] = kos_counter_load(&live->rx_parity);
        f[6] = kos_counter_load(&live->irq_wakes);
        f[7] = kos_counter_load(&live->irq_spurious);
        f[8] = kos_counter_load(&live->rx_noise);
        f[9] = measured;
    }
    mem_copy(wire, f, sizeof(f));
}

void stats_unpack(struct kos_uart_stats* dst, uint8_t const* wire)
{
    mem_copy(dst, wire, sizeof(*dst));
}

uint32_t cook_crlf(uint8_t const* in, uint32_t in_n, uint8_t* out,
                          uint32_t out_cap, uint32_t* taken)
{
    uint32_t c = 0;
    uint32_t t = 0;
    while (t < in_n)
    {
        uint8_t const b = in[t];
        uint32_t need = 1;
        if (b == '\n')
        {
            need = 2;
        }
        if (c + need > out_cap)
        {
            break;
        }
        if (b == '\n')
        {
            out[c] = '\r';
            c++;
        }
        out[c] = b;
        c++;
        t++;
    }
    *taken = t;
    return c;
}

}
