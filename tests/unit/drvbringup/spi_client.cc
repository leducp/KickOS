// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI class of a chip with no engine, over a kos_call that answers with a service's reply: a served
// bus works, its requests say what the caller asked, no window opens, and a reply the service malformed is
// the peer's failure, never the caller's argument.

#include <kickos/driver/spi.h>

#include <kickos/sys.h>
#include <kickos/sys/bus.h>
#include <kickos/sys/errno.h>

#include "window_fake.h"

#include <gtest/gtest.h>

#include <string.h>

#include <vector>

namespace
{
    struct kos_bus_rsp g_rsp;
    uint32_t g_hz = 0u;
    int32_t g_reply_len = 0;
    uint32_t g_calls = 0u;
    kos_cap_t g_ep = KOS_CAP_NONE;
    std::vector<unsigned char> g_request;

    constexpr char BUS[] = "/dev/spi0";
    constexpr kos_cap_t BUS_EP = 2;
}

extern "C"
{
    int32_t kos_call(kos_cap_t ep, void* buf, size_t len, size_t, kos_monotonic_t)
    {
        g_calls++;
        g_ep = ep;
        unsigned char* const p = static_cast<unsigned char*>(buf);
        g_request.assign(p, p + len);
        memcpy(p, &g_rsp, sizeof(g_rsp));
        memcpy(p + sizeof(g_rsp), &g_hz, sizeof(g_hz));
        return g_reply_len;
    }

    kos_cap_t kos_grant_endpoint(char const* name)
    {
        if (strcmp(name, BUS) == 0)
        {
            return BUS_EP;
        }
        return KOS_CAP_NONE;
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
            cfg.irq = KOS_CAP_NONE;
            EXPECT_EQ(kos_spi_bus_open(&bus, BUS, &cfg), 0);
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

    TEST(SpiProxy, the_open_finds_the_endpoint_grant_of_the_name)
    {
        Proxy p;
        EXPECT_EQ(p.bus.ep, BUS_EP);
        EXPECT_EQ(p.bus.regs, 0u) << "a served bus reaches no window";

        struct kos_spi_bus_config cfg = {};
        cfg.irq = KOS_CAP_NONE;
        struct kos_spi_bus other;
        other.ep = BUS_EP;
        other.regs = 0x1234u;
        EXPECT_EQ(kos_spi_bus_open(&other, "/dev/spi1", &cfg), -KOS_ENOENT) << "a name the task was not granted";
        EXPECT_EQ(other.ep, KOS_CAP_NONE);
        EXPECT_EQ(other.regs, 0u);
        EXPECT_EQ(kos_spi_bus_open(&other, nullptr, &cfg), -KOS_EINVAL);
        EXPECT_EQ(kos_spi_bus_open(&other, BUS, nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_spi_bus_open(nullptr, BUS, &cfg), -KOS_EINVAL);
    }

    // The struct at `offset` of the last request.
    template <typename T>
    T sent(size_t offset)
    {
        T out = {};
        EXPECT_LE(offset + sizeof(out), g_request.size());
        if (offset + sizeof(out) <= g_request.size())
        {
            memcpy(&out, g_request.data() + offset, sizeof(out));
        }
        return out;
    }

    TEST(SpiProxy, the_requests_carry_what_the_caller_asked)
    {
        Proxy p;
        reply(4u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 4u));
        struct kos_spi_device_config cfg = {};
        cfg.hz = 1234567u;
        cfg.slot = 3u;
        cfg.mode = KOS_BUS_MODE_CPHA | KOS_BUS_MODE_LSB_FIRST;
        cfg.word_bits = 7u;
        cfg.cs_policy = KOS_BUS_CS_GPIO;
        cfg.cs_index = 5u;
        ASSERT_EQ(kos_spi_device_open(&p.dev, &p.bus, &cfg), 1000000);
        EXPECT_EQ(g_ep, BUS_EP);
        ASSERT_EQ(g_request.size(), sizeof(struct kos_bus_req) + sizeof(struct kos_bus_cfg));
        struct kos_bus_req req = sent<struct kos_bus_req>(0u);
        EXPECT_EQ(req.proto, KOS_BUS_SPI);
        EXPECT_EQ(req.op, KOS_BUS_OP_CONFIG);
        EXPECT_EQ(req.device, 3u);
        EXPECT_EQ(req.nseg, 0u);
        EXPECT_EQ(req.region_cap, -1);
        EXPECT_EQ(req.offset, 0u);
        struct kos_bus_cfg const wire = sent<struct kos_bus_cfg>(sizeof(req));
        EXPECT_EQ(wire.hz, 1234567u);
        EXPECT_EQ(wire.addr, 0u);
        EXPECT_EQ(wire.mode, KOS_BUS_MODE_CPHA | KOS_BUS_MODE_LSB_FIRST);
        EXPECT_EQ(wire.word_bits, 7u);
        EXPECT_EQ(wire.cs_policy, KOS_BUS_CS_GPIO);
        EXPECT_EQ(wire.cs_index, 5u);
        EXPECT_EQ(wire.rsv[0], 0u);
        EXPECT_EQ(wire.rsv[1], 0u);

        reply(5u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 5u));
        unsigned char buf[5] = {0x11u, 0x22u, 0x33u, 0x44u, 0x55u};
        std::vector<unsigned char> const payload(buf, buf + sizeof(buf));
        struct kos_bus_seg const seg[] = {{3u, 0u, 0u}, {2u, 0u, 0u}};
        ASSERT_EQ(kos_spi_transfer(&p.dev, seg, 2u, buf, sizeof(buf)), 5);
        EXPECT_EQ(g_ep, BUS_EP);
        size_t const data = sizeof(struct kos_bus_req) + sizeof(seg);
        ASSERT_EQ(g_request.size(), data + sizeof(buf));
        req = sent<struct kos_bus_req>(0u);
        EXPECT_EQ(req.proto, KOS_BUS_SPI);
        EXPECT_EQ(req.op, KOS_BUS_OP_XFER);
        EXPECT_EQ(req.device, 3u);
        EXPECT_EQ(req.nseg, 2u);
        EXPECT_EQ(req.region_cap, -1);
        EXPECT_EQ(req.offset, 0u);
        EXPECT_EQ(sent<struct kos_bus_seg>(sizeof(req)).len, 3u);
        EXPECT_EQ(sent<struct kos_bus_seg>(sizeof(req) + sizeof(seg[0])).len, 2u);
        EXPECT_EQ(std::vector<unsigned char>(g_request.begin() + static_cast<long>(data), g_request.end()), payload);
    }

    TEST(SpiProxy, a_window_does_not_open_on_a_chip_with_no_engine)
    {
        struct kos_spi_bus_config cfg = {};
        cfg.irq = KOS_CAP_NONE;
        struct kos_spi_bus bus = {};
        bus.ep = BUS_EP;
        bus.regs = 0x1234u;
        EXPECT_EQ(kos_spi_bus_open_window(&bus, 0u, "/raw/spi0", &cfg), -KOS_ENOTSUP);
        EXPECT_EQ(bus.ep, KOS_CAP_NONE);
        EXPECT_EQ(bus.regs, 0u);
        EXPECT_EQ(kos_spi_bus_open_window(nullptr, 0u, "/raw/spi0", &cfg), -KOS_EINVAL);
        EXPECT_EQ(kos_spi_bus_open_window(&bus, 0u, "/raw/spi0", nullptr), -KOS_EINVAL);

        unsigned char window[4] = {};
        kickos::test::g_window = {0u, reinterpret_cast<uintptr_t>(window), sizeof(window), KOS_WINDOW_DEVICE,
                                  "/raw/spi0"};
        EXPECT_EQ(kos_spi_bus_open(&bus, BUS, &cfg), -KOS_ENOTSUP) << "the task holds the window";
        kickos::test::g_window = {};
    }

    TEST(SpiProxy, a_closed_bus_sends_nothing)
    {
        Proxy p;
        reply(4u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 4u));
        ASSERT_EQ(p.open(), 1000000);
        ASSERT_EQ(kos_spi_bus_close(&p.bus), 0);
        uint32_t const calls = g_calls;
        EXPECT_EQ(p.open(), -KOS_EINVAL);
        EXPECT_EQ(p.transfer(4u), -KOS_EINVAL);
        EXPECT_EQ(kos_spi_bus_close(&p.bus), 0);
        EXPECT_EQ(g_calls, calls);
    }

    TEST(SpiProxy, what_the_wire_cannot_carry_is_refused_here)
    {
        Proxy p;
        reply(4u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 4u));
        uint32_t const calls = g_calls;
        for (unsigned i = 0u; i < 3u; i++)
        {
            struct kos_spi_device_config cfg = {};
            cfg.hz = 1000000u;
            cfg.rsv[i] = 1u;
            EXPECT_EQ(kos_spi_device_open(&p.dev, &p.bus, &cfg), -KOS_EINVAL);
        }
        EXPECT_EQ(p.transfer(KOS_SPI_XFER_MAX + 1u), -KOS_EINVAL);
        EXPECT_EQ(g_calls, calls);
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
