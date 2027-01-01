// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The console endpoint's FRAMED arm, against the uart program.
//
// Every arm below is the same assertion: the call RETURNS. A console endpoint carries two
// protocols, and a driver that does not tell a kos_call from a plain send leaves the caller
// parked forever on a reply that cannot come.
//
// The framed WRITE's payload is the one line the gate matches apart from the TAP stream.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>
#include <kickos/sys/console_ring.h> // stats_unpack

#include <stdint.h>

#include "tap.h"

namespace
{
    kos_cap_t CH_EP = KOS_CAP_NONE;
    constexpr kos_cap_t STDOUT_SEAT = KOS_CAP_STDOUT;

    // Clear of kos_uart_op, so a future op cannot turn this into a valid request.
    constexpr uint8_t OP_BOGUS = 200;

    // A WHOLE line, newline included, so the gate can match it on its own.
    char const wire_line[] = "[conabi] framed payload on the wire\n";
    constexpr uint16_t WIRE_LEN = sizeof(wire_line) - 1; // no NUL on the wire

    // The reply header's status, with its len apart: kos_uart_call folds the two into one number.
    int uart_status(kos_cap_t ep, uint8_t* buf, uint8_t op, uint8_t flags, uint16_t len, size_t carried,
                    uint16_t* got)
    {
        int const rc = kos_uart_call_in_place(ep, buf, op, flags, len, carried);
        if (rc < 0)
        {
            return rc;
        }
        struct kos_uart_rsp rsp;
        uint8_t* dp = reinterpret_cast<uint8_t*>(&rsp);
        for (size_t i = 0; i < sizeof(rsp); i++)
        {
            dp[i] = buf[i];
        }
        *got = rsp.len;
        return rsp.status;
    }

    void t_set_mode_nonblock()
    {
        uint8_t buf[KOS_EP_MSG_MAX];
        uint16_t got = 0;
        TAP_CHECK(uart_status(CH_EP, buf, KOS_UART_SET_MODE, KOS_UART_F_NONBLOCK, 0, 0, &got) == 0);
    }

    void t_set_mode_blocking()
    {
        uint8_t buf[KOS_EP_MSG_MAX];
        uint16_t got = 0;
        TAP_CHECK(uart_status(CH_EP, buf, KOS_UART_SET_MODE, 0, 0, 0, &got) == 0);
    }

    void t_set_mode_bad_bit()
    {
        TAP_CHECK(kos_uart_call(CH_EP, KOS_UART_SET_MODE, 0x80, 0, nullptr, nullptr, 0)
                  == -KOS_EINVAL);
    }

    // The sim's wire carries no input: a read answers "nothing yet", and one asking to wait for a
    // byte is refused.
    void t_read_empty()
    {
        TAP_CHECK(kos_uart_call(CH_EP, KOS_UART_READ, 0, 4, nullptr, nullptr, 0) == 0);
        TAP_CHECK(kos_uart_call(CH_EP, KOS_UART_READ, KOS_UART_F_BLOCK, 4, nullptr, nullptr, 0)
                  == -KOS_ENOSYS);
    }

    // Neither seat holds `config`: the rate in place is told to both, and no other one is taken.
    void t_configure_refused()
    {
        TAP_CHECK(kos_uart_configure(CH_EP, 0u, 8u, KOS_UART_PARITY_NONE, 1u, KOS_NEVER) == 115200);
        TAP_CHECK(kos_uart_configure(STDOUT_SEAT, 115200u, 8u, KOS_UART_PARITY_NONE, 1u, KOS_NEVER) == 115200);
        TAP_CHECK(kos_uart_configure(CH_EP, 9600u, 8u, KOS_UART_PARITY_NONE, 1u, KOS_NEVER) == -KOS_EACCES);
    }

    void t_bogus_op_refused()
    {
        TAP_CHECK(kos_uart_call(CH_EP, OP_BOGUS, 0, 0, nullptr, nullptr, 0) == -KOS_EINVAL);
    }

    // A frame claiming more payload than it carried is refused rather than read past.
    void t_short_frame_refused()
    {
        TAP_CHECK(kos_uart_call(STDOUT_SEAT, KOS_UART_WRITE, 0, 64, nullptr, nullptr, 0)
                  == -KOS_EINVAL);
    }

    void t_framed_write()
    {
        uint8_t buf[KOS_EP_MSG_MAX];
        for (uint16_t i = 0; i < WIRE_LEN; i++)
        {
            buf[sizeof(struct kos_uart_req) + i] = static_cast<uint8_t>(wire_line[i]);
        }
        uint16_t took = 0;
        TAP_CHECK(uart_status(STDOUT_SEAT, buf, KOS_UART_WRITE, 0, WIRE_LEN, WIRE_LEN, &took) == 0);
        TAP_CHECK(took == WIRE_LEN);
    }

    // The floor is the framed write alone; the TAP stream reaches the same driver as
    // plain sends.
    void t_stats()
    {
        uint8_t buf[KOS_EP_MSG_MAX];
        uint16_t stlen = 0;
        TAP_CHECK(uart_status(STDOUT_SEAT, buf, KOS_UART_STATS, 0, 0, 0, &stlen) == 0);
        TAP_CHECK(stlen == sizeof(struct kos_uart_stats));
        struct kos_uart_stats s;
        kickos::console::stats_unpack(&s, buf + sizeof(struct kos_uart_rsp));
        TAP_CHECK(kos_counter_load(&s.tx_bytes) >= WIRE_LEN);
        // The stdout seat holds `write` alone, and a writer is told of the transmit counters only.
        TAP_CHECK(kos_counter_load(&s.measured)
                  == (KOS_UART_STAT_TX_BYTES | KOS_UART_STAT_TX_DROPPED));
    }

    uint32_t tx_bytes()
    {
        uint8_t buf[KOS_EP_MSG_MAX];
        uint16_t stlen = 0;
        if (uart_status(STDOUT_SEAT, buf, KOS_UART_STATS, 0, 0, 0, &stlen) != 0)
        {
            return UINT32_MAX;
        }
        struct kos_uart_stats s;
        kickos::console::stats_unpack(&s, buf + sizeof(struct kos_uart_rsp));
        return kos_counter_load(&s.tx_bytes);
    }

    // Bytes sent through a use holding no `write` never reach the wire.
    void t_plain_send_without_write()
    {
        uint32_t const before = tx_bytes();
        char const bytes[] = "[conabi] a send without write\n";
        TAP_CHECK(kos_send(CH_EP, bytes, sizeof(bytes) - 1u, KOS_NEVER) == static_cast<int32_t>(sizeof(bytes) - 1u));
        TAP_CHECK(tx_bytes() == before);
    }

    // The stdout seat writes, and is refused every op that needs `read` or `control`.
    void t_stdout_seat_writes_only()
    {
        uint8_t buf[KOS_EP_MSG_MAX];
        TAP_CHECK(kos_uart_call_in_place(STDOUT_SEAT, buf, KOS_UART_READ, 0, 4, 0) == -KOS_EACCES);
        TAP_CHECK(kos_uart_call_in_place(STDOUT_SEAT, buf, KOS_UART_SET_MODE, 0, 0, 0) == -KOS_EACCES);
        TAP_CHECK(kos_uart_call_in_place(STDOUT_SEAT, buf, KOS_UART_DRAIN, 0, 0, 0) == 0);
        TAP_CHECK(kos_uart_call_in_place(STDOUT_SEAT, buf, KOS_UART_DRAIN, KOS_UART_F_NONBLOCK, 0, 0) == 0);
        TAP_CHECK(kos_uart_call_in_place(STDOUT_SEAT, buf, KOS_UART_DRAIN, 0x80, 0, 0) == -KOS_EINVAL);
    }
}

int main(int, char**)
{
    CH_EP = kickos::apps::endpoint("/svc/console");
    tap::add("set_mode_nonblock", t_set_mode_nonblock);
    tap::add("set_mode_blocking", t_set_mode_blocking);
    tap::add("set_mode_bad_bit", t_set_mode_bad_bit);
    tap::add("read_empty", t_read_empty);
    tap::add("configure_refused", t_configure_refused);
    tap::add("bogus_op_refused", t_bogus_op_refused);
    tap::add("short_frame_refused", t_short_frame_refused);
    tap::add("framed_write", t_framed_write);
    tap::add("stats", t_stats);
    tap::add("stdout_seat_writes_only", t_stdout_seat_writes_only);
    tap::add("plain_send_without_write", t_plain_send_without_write);
    return tap::run_all();
}
