// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The host sim's UARTs, each at 115200 baud, 8N1, and at nothing else. What they send goes to host
// fd 1. The console's receives nothing; the two others receive every byte they send. A loopback UART
// takes FIFO bytes and interrupts once they had the time to leave (arch/sim/sim.cc). It has room again
// once its receiver is read, which is where a driver starts serving an interrupt.

#include <kickos/driver/uart.h>

#include "../front/uart_engine.h"

#include <kickos/chip_limits.h>
#include <kickos/io/mmio.h> // r32
#include <kickos/kos.h>     // sleep_for
#include <kickos/sys/errno.h>

#include <chip_layout.h>

#include <chrono>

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
    constexpr std::chrono::milliseconds LOAD_TIME{1};

    // Registers: the bytes taken since the receiver was last read, the receive FIFO's two indices, and
    // the FIFO, one byte a word.
    constexpr uint32_t FIFO = 32u;
    constexpr uintptr_t TAKEN = 0x00u;
    constexpr uintptr_t RX_IN = 0x04u;
    constexpr uintptr_t RX_OUT = 0x08u;
    constexpr uintptr_t RX_DATA = 0x40u;

    // The line of a loopback UART, or -1 for the console.
    int line_of(uintptr_t regs)
    {
        if (regs == KICKOS_LAYOUT_UART1_BASE)
        {
            return KICKOS_LAYOUT_LINE_UART1_IRQ;
        }
        if (regs == KICKOS_LAYOUT_UART2_BASE)
        {
            return KICKOS_LAYOUT_LINE_UART2_IRQ;
        }
        return -1;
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

int32_t open_window(struct kos_uart* u, uint32_t window, char const*, struct kos_uart_config const* cfg)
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
    r32(found.regs + TAKEN) = 0u;
    r32(found.regs + RX_IN) = 0u;
    r32(found.regs + RX_OUT) = 0u;
    *u = found;
    if (line_of(u->regs) >= 0)
    {
        kos_uart_stats_measure(u->stats, KOS_UART_STAT_RX_BYTES);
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
        dst[got] = static_cast<unsigned char>(r32(u->regs + RX_DATA + 4u * (out % FIFO)));
        got++;
        out++;
    }
    r32(u->regs + RX_OUT) = out;
    r32(u->regs + TAKEN) = in - out;
    kos_counter_increment(&u->stats->rx_bytes, got);
    return static_cast<int32_t>(got);
}

int32_t write(struct kos_uart* u, unsigned char const* src, uint32_t n)
{
    int const line = line_of(u->regs);
    if (line < 0)
    {
        wire(src, n);
        return static_cast<int32_t>(n);
    }
    uint32_t const taken = r32(u->regs + TAKEN);
    uint32_t took = n;
    if (took > FIFO - taken)
    {
        took = FIFO - taken;
    }
    if (took == 0u)
    {
        return 0;
    }
    wire(src, took);
    uint32_t const in = r32(u->regs + RX_IN);
    for (uint32_t i = 0; i < took; i++)
    {
        r32(u->regs + RX_DATA + 4u * ((in + i) % FIFO)) = src[i];
    }
    r32(u->regs + RX_IN) = in + took;
    r32(u->regs + TAKEN) = taken + took;
    // What joins a load under way leaves with it.
    if (taken == 0u)
    {
        union sigval const loaded = {.sival_int = line};
        (void)pthread_sigqueue(pthread_self(), HOST_SIGUSR1, loaded);
    }
    return static_cast<int32_t>(took);
}

int32_t drained(struct kos_uart* u)
{
    if (r32(u->regs + TAKEN) != 0u)
    {
        return -KOS_EBUSY;
    }
    return 0;
}

int32_t flush(struct kos_uart* u)
{
    if (drained(u) != 0)
    {
        kos::sleep_for(LOAD_TIME);
    }
    return 0;
}

int32_t close(struct kos_uart*)
{
    return 0;
}

}
