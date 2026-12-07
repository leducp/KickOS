// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The UART announce's polled write over a fake transmitter: a channel that never takes a byte
// costs one byte's poll, not one per byte of the string.

#include <kickos/sys/uart_service.h>

#include <gtest/gtest.h>

#include <string>

namespace uart = kickos::uart;

namespace
{
    uint32_t g_room = 0u;
    uint32_t g_writes = 0u;
    std::string g_wire;
}

extern "C"
{
    int32_t kos_uart_drained(struct kos_uart* u);

    uint32_t kos_uart_read(struct kos_uart*, unsigned char*, uint32_t)
    {
        return 0u;
    }

    uint32_t kos_uart_write(struct kos_uart*, unsigned char const* src, uint32_t n)
    {
        g_writes++;
        uint32_t took = 0u;
        while (took < n and g_room > 0u)
        {
            g_wire.push_back(static_cast<char>(src[took]));
            g_room--;
            took++;
        }
        return took;
    }

    int32_t kos_uart_flush(struct kos_uart*)
    {
        return 0;
    }

    int32_t kos_uart_drained(struct kos_uart*)
    {
        return 0;
    }

    int32_t kos_uart_close(struct kos_uart*)
    {
        return 0;
    }
}

namespace
{
    void fresh(uint32_t room)
    {
        g_room = room;
        g_writes = 0u;
        g_wire.clear();
    }

    TEST(UartAnnounce, a_channel_with_room_takes_the_whole_string)
    {
        fresh(64u);
        struct kos_uart dev = {};
        uart::win_puts(&dev, "[uart] up\n");
        EXPECT_EQ(g_wire, "[uart] up\n");
        EXPECT_EQ(g_writes, 10u);
    }

    TEST(UartAnnounce, a_stalled_channel_costs_one_byte_poll_for_the_whole_string)
    {
        fresh(3u);
        struct kos_uart dev = {};
        uart::win_puts(&dev, "[uart] up\n");
        EXPECT_EQ(g_wire, "[ua");
        EXPECT_EQ(g_writes, 3u + uart::KOS_UART_TX_SPIN_MAX);
    }
}
