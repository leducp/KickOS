// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// pl011 <the UART> <the path it serves>: a console driver over a PL011's registers, polled, that serves
// WRITES plain sends per instance and then returns. Each instance marks its start and its end on the
// wire itself, then stops the UART and writes one byte into it.

#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/uart.h>

#include <stdint.h>
#include <string.h>

namespace
{
    constexpr uint32_t WRITES = 5u;

    constexpr uintptr_t UART_DR = 0x00u;
    constexpr uintptr_t UART_FR = 0x18u;
    constexpr uintptr_t UART_CR = 0x30u;
    constexpr uintptr_t UART_IMSC = 0x38u;
    constexpr uint32_t UART_INT_TX = 1u << 5;
    constexpr uint32_t UART_FR_BUSY = 1u << 3;
    constexpr uint32_t UART_FR_TXFF = 1u << 5;
    constexpr uint32_t FLUSH_POLL_MAX = 1000000u;

    void put(uintptr_t base, char c)
    {
        volatile uint32_t* const fr = reinterpret_cast<volatile uint32_t*>(base + UART_FR);
        volatile uint32_t* const dr = reinterpret_cast<volatile uint32_t*>(base + UART_DR);
        while ((*fr & UART_FR_TXFF) != 0u)
        {
        }
        *dr = static_cast<uint8_t>(c);
    }

    // BUSY stays set until the last stop bit has left the shift register.
    int32_t drain(uintptr_t base)
    {
        volatile uint32_t* const fr = reinterpret_cast<volatile uint32_t*>(base + UART_FR);
        for (uint32_t i = 0; i < FLUSH_POLL_MAX; i++)
        {
            if ((*fr & UART_FR_BUSY) == 0u)
            {
                return 0;
            }
        }
        return -KOS_EBUSY;
    }

    // The kernel console's line ending on this board, so a reader sees one wire either way.
    void write(uintptr_t base, char const* buf, size_t n)
    {
        for (size_t i = 0; i < n; i++)
        {
            if (buf[i] == '\n')
            {
                put(base, '\r');
            }
            put(base, buf[i]);
        }
    }

    void write_text(uintptr_t base, char const* s)
    {
        write(base, s, strlen(s));
    }
}

int main(int, char** argv)
{
    struct kos_window window;
    kos_cap_t ep = KOS_CAP_NONE;
    if (kos_find_device(argv[1], &window) != 0 or kos_find_served(argv[2], &ep) != 0)
    {
        return KOS_EACCES;
    }
    uintptr_t const base = reinterpret_cast<uintptr_t>(window.address);
    write_text(base, "pl011: serving\n");
    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, ep, 0u, KOS_NEVER);
    char msg[KOS_EP_MSG_MAX];
    uint32_t served = 0;
    while (served < WRITES)
    {
        int32_t const n = kos_reply_recv(KOS_REPLY_NONE, msg, kos_call_lens_pack(0u, sizeof(msg)), &opts);
        if (n < 0)
        {
            return -n;
        }
        bool const writer = kos_badge_grants(opts.info.badge, KOS_RIGHT_WRITE);
        if (opts.info.reply_to != KOS_REPLY_NONE)
        {
            struct kos_uart_rsp rsp = {};
            rsp.status = -KOS_ENOSYS;
            if (not writer)
            {
                rsp.status = -KOS_EACCES;
            }
            else if (static_cast<size_t>(n) >= sizeof(struct kos_uart_req) and msg[0] == KOS_UART_DRAIN)
            {
                rsp.status = drain(base);
            }
            (void)kos_reply(opts.info.reply_to, &rsp, sizeof(rsp));
        }
        else if (writer and n != 0)
        {
            write(base, msg, static_cast<size_t>(n));
            served++;
        }
    }
    write_text(base, "pl011: served its writes, exiting\n");
    (void)drain(base);
    // The kernel's reclaim must undo both. The byte into the stopped UART is the gate's control.
    *reinterpret_cast<volatile uint32_t*>(base + UART_IMSC) = UART_INT_TX;
    *reinterpret_cast<volatile uint32_t*>(base + UART_CR) = 0u;
    put(base, '\n');
    return 0;
}
