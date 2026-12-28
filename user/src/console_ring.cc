// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ring side of a published console. The contract for each function is stated at its
// declaration in <kickos/sys/console_ring.h>.

#include <kickos/sys/console_ring.h>

#include <kickos/sys/bytes.h> // mem_copy
#include <kickos/sys/console_service.h>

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

void events_init(Events* events, struct kos_driver_instance const* in)
{
    events->tx_short = 0u;
    events->first = KOS_SPAWN_DELEGATED_CAP0 + 1u + in->line_count;
    events->readers = in->readers;
    events->writers = in->writers;
}

void events_raise(Events const* events, uint32_t told)
{
    for (uint32_t i = 0; told != 0u; i++)
    {
        if ((told & 1u) != 0u)
        {
            // -KOS_EALREADY where the watcher has not taken the last one yet.
            (void)kos_notify(static_cast<kos_cap_t>(events->first + i));
        }
        told = told >> 1;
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

void stats_pack(uint8_t* wire, struct kos_uart_stats const* live, uint32_t tx_lost, uint32_t badge)
{
    uint32_t f[KOS_UART_STATS_WORDS] = {};
    uint32_t const measured = kos_counter_load(&live->measured);
    f[0] = kos_counter_load(&live->tx_bytes);
    f[2] = kos_counter_load(&live->tx_dropped) + tx_lost;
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

uint32_t tx_write(struct kos_byte_ring* tx, struct kos_uart_stats* stats,
                         uint8_t const* p, uint32_t n)
{
    uint32_t const took = kos_byte_ring_push(tx, p, n);
    kos_counter_increment(&stats->tx_bytes, took);
    (void)kos_notify(KOS_CONSOLE_CAP_DOORBELL);
    return took;
}

uint32_t flush(struct kos_byte_ring* tx, Atomic<uint32_t, Order::RELAXED> const* inflight)
{
    for (uint32_t i = 0; i < KOS_CONSOLE_FLUSH_MAX; i++)
    {
        uint32_t left = kos_byte_ring_used(tx);
        if (inflight != nullptr)
        {
            left += *inflight;
        }
        if (left == 0u)
        {
            return 0;
        }
        (void)kos_notify(KOS_CONSOLE_CAP_DOORBELL);
        kos::sleep_for(KOS_CONSOLE_FLUSH_SLEEP);
    }
    uint32_t left = kos_byte_ring_used(tx);
    if (inflight != nullptr)
    {
        left += *inflight;
    }
    return left;
}

uint32_t push_all(struct kos_byte_ring* tx, struct kos_uart_stats* stats,
                         uint8_t const* p, uint32_t n)
{
    uint32_t off = tx_write(tx, stats, p, n);
    while (off < n)
    {
        kos::sleep_for(KOS_CONSOLE_FLUSH_SLEEP);
        off += tx_write(tx, stats, p + off, n - off);
    }
    return off;
}

uint32_t push_some(struct kos_byte_ring* tx, struct kos_uart_stats* stats,
                          uint8_t const* p, uint32_t n, uint32_t mode)
{
    if ((mode & static_cast<uint32_t>(KOS_UART_F_NONBLOCK)) != 0u)
    {
        return tx_write(tx, stats, p, n);
    }
    return push_all(tx, stats, p, n);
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

uint32_t write_console(struct kos_byte_ring* tx, struct kos_uart_stats* stats,
                             uint8_t const* p, uint32_t n, uint32_t mode)
{
#if KICKOS_CONSOLE_CRLF
    // n == 0 must reach the pump in BOTH postures: the doorbell count must not depend on
    // the CRLF posture.
    if (n == 0u)
    {
        return push_some(tx, stats, p, 0u, mode);
    }
    uint8_t cooked[KOS_CONSOLE_COOK_CHUNK];
    uint32_t in_done = 0;
    while (in_done < n)
    {
        uint32_t take = 0;
        uint32_t const c =
            cook_crlf(p + in_done, n - in_done, cooked, KOS_CONSOLE_COOK_CHUNK, &take);
        if (push_some(tx, stats, cooked, c, mode) < c)
        {
            return in_done;
        }
        in_done += take;
    }
    return n;
#else
    return push_some(tx, stats, p, n, mode);
#endif
}

}
