// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI proxy client over a kos_call that answers with a misbehaving service's reply: a reply
// the service malformed is the peer's failure, never the caller's argument.

#include <kickos/driver/spi.h>

#include <kickos/sys/bus.h>
#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

#include <string.h>

namespace
{
    struct kos_bus_rsp g_rsp;
    uint32_t g_hz = 0u;
    int32_t g_reply_len = 0;
}

extern "C"
{
    int32_t kos_call(kos_cap_t, void* buf, size_t, size_t, kos_monotonic_t)
    {
        unsigned char* const p = static_cast<unsigned char*>(buf);
        memcpy(p, &g_rsp, sizeof(g_rsp));
        memcpy(p + sizeof(g_rsp), &g_hz, sizeof(g_hz));
        return g_reply_len;
    }
}

namespace
{
    struct Proxy
    {
        struct kos_spi_bus bus = {};
        struct kos_spi_device dev = {};

        Proxy()
        {
            struct kos_spi_bus_config cfg = {};
            cfg.ep = 2;
            cfg.irq = KOS_CAP_NONE;
            EXPECT_EQ(kos_spi_bus_open(&bus, &cfg), 0);
            dev.bus = &bus;
        }

        int32_t open()
        {
            struct kos_spi_device_config cfg = {};
            cfg.hz = 1000000u;
            return kos_spi_device_open(&dev, &bus, &cfg);
        }

        int32_t transfer(uint32_t len)
        {
            unsigned char buf[8] = {};
            struct kos_bus_seg seg = {};
            seg.len = static_cast<uint16_t>(len);
            return kos_spi_transfer(&dev, &seg, 1u, buf, len);
        }
    };

    void reply(uint16_t len, int32_t message_len)
    {
        g_rsp = {};
        g_rsp.len = len;
        g_hz = 1000000u;
        g_reply_len = message_len;
    }

    TEST(SpiProxy, a_reply_shorter_than_its_header_is_an_io_error)
    {
        Proxy p;
        reply(4u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) - 1u));
        EXPECT_EQ(p.open(), -KOS_EIO);
        EXPECT_EQ(p.transfer(4u), -KOS_EIO);
    }

    TEST(SpiProxy, a_config_reply_without_a_rate_is_an_io_error)
    {
        Proxy p;
        reply(2u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 2u));
        EXPECT_EQ(p.open(), -KOS_EIO);
        reply(4u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 4u));
        EXPECT_EQ(p.open(), 1000000);
    }

    TEST(SpiProxy, a_transfer_answered_short_is_an_io_error)
    {
        Proxy p;
        reply(2u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 2u));
        EXPECT_EQ(p.transfer(4u), -KOS_EIO);
        reply(4u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 4u));
        EXPECT_EQ(p.transfer(4u), 4);
    }
}
