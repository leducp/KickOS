// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The host sim's UARTs, each at 115200 baud, 8N1, and at nothing else. What they send goes to host
// fd 1. The console's receives nothing; the two others receive every byte they send. A loopback UART
// takes TX_FIFO bytes, which leave together LOAD_NS later and interrupt then (arch/sim/sim.cc). Its state is
// in its registers, so that each kernel of a host process has its own.

#include <kickos/driver/uart.h>

#include <kickos/driver/board_lookup.h> // board_text_equal

#include "../front/uart_engine.h"
#include "../front/uart_pins.h" // uart_row

#include <kickos/io/mmio.h> // r32
#include <kickos/sys.h>     // kos_monotonic_now, kos_sleep_for
#include <kickos/sys/errno.h>

#include <chip_layout.h>

#include <stddef.h>
#include <stdint.h>

// The host's, declared rather than included: this TU is built freestanding and must not pull host
// headers. pthread_t is an unsigned long. arch/sim/sim.cc takes SIGUSR1 queued with a UART's line for
// a FIFO its driver filled.
extern "C" long write(int, void const*, unsigned long);
extern "C" int* __errno_location(void);
extern "C" unsigned long pthread_self(void);
union sigval
{
    int sival_int;
    void* sival_ptr;
};
extern "C" int pthread_sigqueue(unsigned long, int, union sigval);

namespace
{
    constexpr int HOST_EINTR = 4;
    constexpr int HOST_SIGUSR1 = 10;
    constexpr int32_t BAUD = 115200;
    constexpr int64_t LOAD_NS = 1000000; // arch/sim/sim.cc, UART_LOAD_NS

    constexpr uint32_t TX_FIFO = 32u;
    constexpr uint32_t RX_FIFO = 256u;

    // Registers: the bytes of the load under way, when it will have left (a 64-bit time), the receive
    // FIFO's two indices, the bytes it had no room for, and the FIFO, one byte a word.
    constexpr uintptr_t TX_LOADED = 0x00u;
    constexpr uintptr_t TX_LEFT_AT = 0x08u;
    constexpr uintptr_t RX_IN = 0x10u;
    constexpr uintptr_t RX_OUT = 0x14u;
    constexpr uintptr_t RX_LOST = 0x18u;
    constexpr uintptr_t RX_DATA = 0x400u;

    int64_t volatile& left_at(struct kos_uart const* u)
    {
        return *reinterpret_cast<int64_t volatile*>(u->regs + TX_LEFT_AT);
    }

    // Kept in the handle's engine word, 0 for the console.
    int line_of(char const* device)
    {
        auto const* const row = kickos::driver::front::uart_row(device);
        if (row != nullptr and kickos::driver::board_text_equal(row->device, "/raw/uart1"))
        {
            return KICKOS_LAYOUT_LINE_UART1_IRQ;
        }
        if (row != nullptr and kickos::driver::board_text_equal(row->device, "/raw/uart2"))
        {
            return KICKOS_LAYOUT_LINE_UART2_IRQ;
        }
        return 0;
    }

    // fd 1 is a pipe under a harness, and a scheduling signal (no SA_RESTART) can interrupt the write.
    void wire(unsigned char const* bytes, uint32_t n)
    {
        uint32_t done = 0;
        while (done < n)
        {
            long const put = write(1, bytes + done, n - done);
            if (put > 0)
            {
                done += static_cast<uint32_t>(put);
            }
            else if (put == 0 or *__errno_location() != HOST_EINTR)
            {
                return;
            }
        }
    }
}

namespace kickos::uart::engine
{

int32_t open_window(struct kos_uart* u, uint32_t window, char const* device,
                    struct kos_uart_config const* cfg)
{
    struct kos_uart found;
    int32_t const bad = kickos::driver::front::uart_open_begin(u, window, cfg, &found);
    if (bad != 0)
    {
        return bad;
    }
    if ((cfg->baud != 0u and cfg->baud != static_cast<uint32_t>(BAUD)) or cfg->data_bits != 8u
        or cfg->parity != KOS_UART_PARITY_NONE or cfg->stop_bits != 1u)
    {
        return -KOS_ENOTSUP;
    }
    if (flush(&found) != 0)
    {
        return -KOS_EBUSY;
    }
    r32(found.regs + TX_LOADED) = 0u;
    r32(found.regs + RX_IN) = 0u;
    r32(found.regs + RX_OUT) = 0u;
    r32(found.regs + RX_LOST) = 0u;
    found.engine_word = static_cast<uint16_t>(line_of(device));
    *u = found;
    if (u->engine_word != 0u)
    {
        kos_uart_stats_measure(u->stats, KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_DROPPED);
    }
    return BAUD;
}

int32_t read(struct kos_uart* u, unsigned char* dst, uint32_t n)
{
    uint32_t const in = r32(u->regs + RX_IN);
    uint32_t out = r32(u->regs + RX_OUT);
    uint32_t got = 0;
    while (got < n and out != in)
    {
        dst[got] = static_cast<unsigned char>(r32(u->regs + RX_DATA + 4u * (out % RX_FIFO)));
        got++;
        out++;
    }
    r32(u->regs + RX_OUT) = out;
    kos_counter_increment(&u->stats->rx_dropped, r32(u->regs + RX_LOST));
    r32(u->regs + RX_LOST) = 0u;
    kos_counter_increment(&u->stats->rx_bytes, got);
    return static_cast<int32_t>(got);
}

int32_t write(struct kos_uart* u, unsigned char const* src, uint32_t n)
{
    if (u->engine_word == 0u)
    {
        wire(src, n);
        return static_cast<int32_t>(n);
    }
    uint32_t loaded = 0u;
    if (drained(u) != 0)
    {
        loaded = r32(u->regs + TX_LOADED);
    }
    uint32_t took = n;
    if (took > TX_FIFO - loaded)
    {
        took = TX_FIFO - loaded;
    }
    if (took == 0u)
    {
        return 0;
    }
    wire(src, took);
    uint32_t in = r32(u->regs + RX_IN);
    for (uint32_t i = 0; i < took; i++)
    {
        if (in - r32(u->regs + RX_OUT) == RX_FIFO)
        {
            r32(u->regs + RX_LOST) = r32(u->regs + RX_LOST) + 1u;
            continue;
        }
        r32(u->regs + RX_DATA + 4u * (in % RX_FIFO)) = src[i];
        in++;
    }
    r32(u->regs + RX_IN) = in;
    r32(u->regs + TX_LOADED) = loaded + took;
    // What joins a load under way leaves with it.
    if (loaded == 0u)
    {
        left_at(u) = kos_monotonic_now().ns + LOAD_NS;
        union sigval const started = {.sival_int = u->engine_word};
        (void)pthread_sigqueue(pthread_self(), HOST_SIGUSR1, started);
    }
    return static_cast<int32_t>(took);
}

int32_t drained(struct kos_uart* u)
{
    if (kos_monotonic_now().ns < left_at(u))
    {
        return -KOS_EBUSY;
    }
    return 0;
}

int32_t flush(struct kos_uart* u)
{
    int64_t left = left_at(u) - kos_monotonic_now().ns;
    while (left > 0)
    {
        kos_sleep_for(kos_ns(left));
        left = left_at(u) - kos_monotonic_now().ns;
    }
    return 0;
}

int32_t close(struct kos_uart*)
{
    return 0;
}

}
