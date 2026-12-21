// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A packaged console driver over a PL011's window, polled, whose one thread serves WRITES plain
// sends per instance and then exits, which ends its task. Each instance marks its start and its
// end on the wire itself, then stops the UART and writes one byte into it. A kos_call is answered
// -KOS_ENOSYS.

#include <kickos/driver/declared/testpl011.h>
#include <kickos/sys/driver_service.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/uart.h>

#include <stdint.h>

namespace drv = kickos::driver;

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
        size_t n = 0;
        while (s[n] != '\0')
        {
            n++;
        }
        write(base, s, n);
    }

    void service(void*)
    {
        // Where this thread reaches its window, which a translating board chooses.
        struct kos_window window = {};
        if (kos_window_get(0u, &window) != 0)
        {
            drv::trap();
        }
        uintptr_t const base = window.base;
        write_text(base, "testpl011: serving\n");
        union
        {
            char bytes[KOS_EP_MSG_MAX];
            struct kos_uart_rsp rsp;
        } msg;
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, KOS_SPAWN_DELEGATED_CAP0, 0u, KOS_NEVER);
        kos_cap_t reply_cap = KOS_CAP_NONE;
        size_t reply_len = 0;
        uint32_t served = 0;
        while (served < WRITES)
        {
            // Seated: a zeroed one is stdout's reserved index rather than the empty capability.
            opts.info.reply_cap = KOS_CAP_NONE;
            int32_t const n = kos_reply_recv(reply_cap, msg.bytes, kos_call_lens_pack(reply_len, sizeof(msg)), &opts);
            reply_cap = KOS_CAP_NONE;
            reply_len = 0;
            if (n < 0)
            {
                drv::trap();
            }
            if (not kos_badge_grants(opts.info.badge, KOS_RIGHT_WRITE))
            {
                if (opts.info.reply_cap != KOS_CAP_NONE)
                {
                    msg.rsp.status = -KOS_EACCES;
                    msg.rsp.len = 0;
                    msg.rsp.rsv = 0;
                    reply_len = sizeof(msg.rsp);
                    reply_cap = opts.info.reply_cap;
                }
                continue;
            }
            if (opts.info.reply_cap != KOS_CAP_NONE)
            {
                int32_t status = -KOS_ENOSYS;
                if (static_cast<size_t>(n) >= sizeof(struct kos_uart_req) and msg.bytes[0] == KOS_UART_DRAIN)
                {
                    status = drain(base);
                }
                msg.rsp.status = status;
                msg.rsp.len = 0;
                msg.rsp.rsv = 0;
                reply_len = sizeof(msg.rsp);
                reply_cap = opts.info.reply_cap;
                continue;
            }
            if (n == 0)
            {
                continue;
            }
            write(base, msg.bytes, static_cast<size_t>(n));
            served++;
        }
        write_text(base, "testpl011: served its writes, exiting\n");
        (void)drain(base);
        // The kernel's reclaim must undo both. The byte into the stopped UART is the gate's control.
        *reinterpret_cast<volatile uint32_t*>(base + UART_IMSC) = UART_INT_TX;
        *reinterpret_cast<volatile uint32_t*>(base + UART_CR) = 0u;
        put(base, '\n');
        kos_exit(0);
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;

    static_assert(drv::valid(k_desc), "the testpl011 descriptor is not a driver shape");
}

extern "C" int testpl011_start(struct kos_driver_instance* instance)
{
    return drv::bring_up(k_desc, instance);
}
