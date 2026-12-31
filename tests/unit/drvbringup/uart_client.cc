// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The client calls of <kickos/sys/uart.h> against a service that misbehaves: its reply is forged here.

#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>

#include <gtest/gtest.h>

#include <string.h>

namespace
{
    struct kos_uart_rsp g_forged;
    int32_t g_forged_len = 0;

    // A reply of `message_len` bytes in all, whose header says `len`.
    void forge(uint16_t len, int32_t message_len)
    {
        g_forged = {};
        g_forged.len = len;
        g_forged_len = message_len;
    }

    int call(uint8_t op, uint16_t len)
    {
        uint8_t msg[KOS_EP_MSG_MAX] = {};
        return kos_uart_call_in_place(2, msg, op, 0, len, 0);
    }
}

extern "C"
{
    int32_t kos_call(kos_cap_t, void* buf, size_t, size_t, kos_monotonic_t)
    {
        memcpy(buf, &g_forged, sizeof(g_forged));
        return g_forged_len;
    }
}

TEST(UartClient, a_reply_shorter_than_its_header_is_an_io_error)
{
    forge(0u, static_cast<int32_t>(sizeof(struct kos_uart_rsp) - 1u));
    EXPECT_EQ(call(KOS_UART_READ, 4), -KOS_EIO);
}

TEST(UartClient, a_reply_counts_no_more_payload_than_it_carries)
{
    forge(200u, static_cast<int32_t>(sizeof(struct kos_uart_rsp) + 8u));
    EXPECT_EQ(call(KOS_UART_READ, 24), 8);
    EXPECT_EQ(call(KOS_UART_STATS, 0), 8);
    uint8_t rx[24];
    EXPECT_EQ(kos_uart_call(2, KOS_UART_READ, 0, sizeof(rx), nullptr, rx, sizeof(rx)), 8);
    EXPECT_EQ(call(KOS_UART_WRITE, 200), 200) << "a write's len counts bytes accepted";
}

TEST(UartClient, the_count_returned_is_the_count_copied)
{
    forge(16u, static_cast<int32_t>(sizeof(struct kos_uart_rsp) + 16u));
    uint8_t rx[4];
    EXPECT_EQ(kos_uart_call(2, KOS_UART_READ, 0, 16, nullptr, rx, sizeof(rx)), 4);
}

TEST(UartClient, a_configure_reply_with_no_rate_is_an_io_error)
{
    forge(0u, static_cast<int32_t>(sizeof(struct kos_uart_rsp)));
    EXPECT_EQ(kos_uart_configure(2, 9600u, 8u, KOS_UART_PARITY_NONE, 1u, KOS_NEVER), -KOS_EIO);
}
