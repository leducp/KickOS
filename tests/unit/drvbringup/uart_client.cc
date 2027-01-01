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
    int32_t g_result = 0;
    int32_t g_reply_len = 0;

    // An answer of `result` with `data` bytes behind it.
    void forge(int32_t result, int32_t data)
    {
        g_result = result;
        g_reply_len = KOS_ANSWER_DATA + data;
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
        memcpy(buf, &g_result, sizeof(g_result));
        return g_reply_len;
    }
}

TEST(UartClient, an_answer_with_no_whole_result_is_an_io_error)
{
    forge(0, -1);
    EXPECT_EQ(call(KOS_UART_READ, 4), -KOS_EIO);
    EXPECT_EQ(kos_uart_configure(2, 9600u, 8u, KOS_UART_PARITY_NONE, 1u, KOS_NEVER), -KOS_EIO);
}

TEST(UartClient, a_result_that_promises_more_data_than_came_is_an_io_error)
{
    forge(200, 8);
    EXPECT_EQ(call(KOS_UART_READ, 24), -KOS_EIO);
    EXPECT_EQ(call(KOS_UART_STATS, 0), -KOS_EIO);
    EXPECT_EQ(call(KOS_UART_WRITE, 200), 200) << "a write's result counts bytes accepted";
    forge(8, 8);
    uint8_t rx[24];
    EXPECT_EQ(kos_uart_call(2, KOS_UART_READ, 0, sizeof(rx), nullptr, rx, sizeof(rx)), 8);
}

TEST(UartClient, the_count_returned_is_the_count_copied)
{
    forge(16, 16);
    uint8_t rx[4];
    EXPECT_EQ(kos_uart_call(2, KOS_UART_READ, 0, 16, nullptr, rx, sizeof(rx)), 4);
}

TEST(UartClient, a_configure_returns_the_rate)
{
    forge(9600, 0);
    EXPECT_EQ(kos_uart_configure(2, 9600u, 8u, KOS_UART_PARITY_NONE, 1u, KOS_NEVER), 9600);
}
