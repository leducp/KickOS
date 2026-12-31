// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI class on a served bus, over a kos_call that answers with a service's reply: its requests say
// what the caller asked, and a reply the service malformed is the peer's failure, never the caller's
// argument.

#include <kickos/driver/spi.h>

#include <kickos/sys.h>
#include <kickos/sys/bus.h>
#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

#include <string.h>

#include <string>
#include <vector>

namespace
{
    struct kos_bus_rsp g_rsp;
    uint32_t g_hz = 0u;
    int32_t g_reply_len = 0;
    uint32_t g_calls = 0u;
    kos_cap_t g_ep = KOS_CAP_NONE;
    int64_t g_until = 0;
    std::vector<unsigned char> g_request;

    constexpr char BUS[] = "/dev/spi0";
    constexpr kos_cap_t BUS_EP = 2;
    constexpr kos_cap_t HOLD_EP = 3;
    // Past 32 bits, so that the wire carries both words of a deadline.
    constexpr int64_t NOW = 0x500000007;
    constexpr kos_monotonic_t UNTIL = {NOW + 1000000};
}

extern "C"
{
    int64_t kickos_monotonic_now(void)
    {
        return NOW;
    }

    int32_t kos_call(kos_cap_t ep, void* buf, size_t len, size_t, kos_monotonic_t until)
    {
        g_calls++;
        g_ep = ep;
        g_until = until.ns;
        unsigned char* const p = static_cast<unsigned char*>(buf);
        g_request.assign(p, p + len);
        memcpy(p, &g_rsp, sizeof(g_rsp));
        memcpy(p + sizeof(g_rsp), &g_hz, sizeof(g_hz));
        return g_reply_len;
    }
}

extern "C" int kos_find_endpoint(char const* path, kos_cap_t* out)
{
    *out = 0u;
    if (strcmp(path, BUS) == 0)
    {
        *out = BUS_EP;
        return 0;
    }
    return -KOS_ENOENT;
}

extern "C" int kos_find_hold(char const*, kos_cap_t* out)
{
    *out = HOLD_EP;
    return 0;
}

namespace
{
    struct Proxy
    {
        struct kos_spi_bus bus = {};
        struct kos_spi_device dev = {};

        Proxy()
        {
            EXPECT_EQ(kos_spi_bus_connect(&bus, BUS), 0);
            dev.bus = &bus;
        }

        int32_t open()
        {
            struct kos_spi_device_config cfg = {};
            cfg.hz = 1000000u;
            int32_t const rc = kos_spi_device_open(&dev, &bus, &cfg);
            if (rc != 0)
            {
                return rc;
            }
            return static_cast<int32_t>(dev.hz); // the rate, for the cases to check
        }

        int32_t transfer(uint32_t len)
        {
            unsigned char buf[8] = {};
            return kos_spi_transfer(&dev, buf, buf, len, UNTIL);
        }
    };

    void reply(uint16_t len, int32_t message_len)
    {
        g_rsp = {};
        g_rsp.len = len;
        g_hz = 1000000u;
        g_reply_len = message_len;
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

    // The rate asked and not the one answered, so that the service derives the same divider each time.
    void expect_setting(struct kos_bus_req const& req)
    {
        EXPECT_EQ(req.hz, 1234567u);
        EXPECT_EQ(req.addr, 0u);
        EXPECT_EQ(req.mode, KOS_BUS_MODE_CPHA | KOS_BUS_MODE_LSB_FIRST);
        EXPECT_EQ(req.word_bits, 7u);
    }

    TEST(SpiProxy, the_requests_carry_what_the_caller_asked)
    {
        Proxy p;
        reply(4u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 4u));
        struct kos_spi_device_config cfg = {};
        cfg.hz = 1234567u;
        cfg.cs = 3u;
        cfg.mode = KOS_BUS_MODE_CPHA | KOS_BUS_MODE_LSB_FIRST;
        cfg.word_bits = 7u;
        ASSERT_EQ(kos_spi_device_open(&p.dev, &p.bus, &cfg), 0);
        ASSERT_EQ(p.dev.hz, 1000000u);
        EXPECT_EQ(g_ep, BUS_EP);
        ASSERT_EQ(g_request.size(), sizeof(struct kos_bus_req));
        struct kos_bus_req req = sent<struct kos_bus_req>(0u);
        EXPECT_EQ(req.proto, KOS_BUS_SPI);
        EXPECT_EQ(req.op, KOS_BUS_OP_CONFIG);
        EXPECT_EQ(req.device, 3u);
        EXPECT_EQ(req.nseg, 0u);
        expect_setting(req);

        reply(5u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 5u));
        unsigned char buf[5] = {0x11u, 0x22u, 0x33u, 0x44u, 0x55u};
        std::vector<unsigned char> const payload(buf, buf + sizeof(buf));
        ASSERT_EQ(kos_spi_transfer(&p.dev, buf, buf, sizeof(buf), UNTIL), 0);
        EXPECT_EQ(g_ep, BUS_EP);
        EXPECT_EQ(g_until, UNTIL.ns);
        size_t const data = sizeof(struct kos_bus_req) + sizeof(struct kos_bus_deadline);
        ASSERT_EQ(g_request.size(), data + sizeof(buf));
        req = sent<struct kos_bus_req>(0u);
        EXPECT_EQ(req.proto, KOS_BUS_SPI);
        EXPECT_EQ(req.op, KOS_BUS_OP_XFER);
        EXPECT_EQ(req.device, 3u);
        EXPECT_EQ(req.nseg, 0u);
        expect_setting(req);
        struct kos_bus_deadline const deadline = sent<struct kos_bus_deadline>(sizeof(req));
        EXPECT_EQ(deadline.lo, static_cast<uint32_t>(UNTIL.ns));
        EXPECT_EQ(deadline.hi, 5u);
        EXPECT_EQ(std::vector<unsigned char>(g_request.begin() + static_cast<long>(data), g_request.end()), payload);
    }

    TEST(SpiProxy, a_transaction_is_bounded_by_its_deadline_which_its_begin_carries)
    {
        Proxy p;
        reply(0u, static_cast<int32_t>(sizeof(struct kos_bus_rsp)));
        ASSERT_EQ(kos_spi_begin(&p.dev, UNTIL), 0);
        EXPECT_EQ(g_ep, BUS_EP);
        EXPECT_EQ(g_until, UNTIL.ns);
        ASSERT_EQ(g_request.size(), sizeof(struct kos_bus_req) + sizeof(struct kos_bus_deadline));
        EXPECT_EQ(sent<struct kos_bus_req>(0u).op, KOS_BUS_OP_BEGIN);
        struct kos_bus_deadline const deadline = sent<struct kos_bus_deadline>(sizeof(struct kos_bus_req));
        EXPECT_EQ(deadline.lo, static_cast<uint32_t>(UNTIL.ns));
        EXPECT_EQ(deadline.hi, 5u);

        reply(4u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 4u));
        EXPECT_EQ(p.transfer(4u), 0);
        EXPECT_EQ(g_ep, HOLD_EP);
        EXPECT_EQ(g_until, UNTIL.ns) << "a service that died and was started again never answers there";
        EXPECT_EQ(g_request.size(), sizeof(struct kos_bus_req) + sizeof(struct kos_bus_deadline) + 4u);

        // The kernel ends the call at the deadline, whatever the service still clocks.
        g_reply_len = -KOS_ETIMEDOUT;
        EXPECT_EQ(p.transfer(4u), -KOS_ETIMEDOUT);
        uint32_t const calls = g_calls;
        EXPECT_EQ(p.transfer(4u), -KOS_ETIMEDOUT);
        EXPECT_EQ(kos_spi_end(&p.dev), -KOS_ETIMEDOUT);
        EXPECT_EQ(g_calls, calls) << "the transaction is over, and nothing more is sent";
    }

    TEST(SpiProxy, a_dead_service_ends_a_transfer)
    {
        Proxy p;
        for (int32_t const rc : {-KOS_ECONNREFUSED, -KOS_EPIPE})
        {
            g_reply_len = rc;
            EXPECT_EQ(p.transfer(4u), rc);
        }
    }

    TEST(SpiProxy, a_closed_bus_sends_nothing)
    {
        Proxy p;
        reply(4u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 4u));
        ASSERT_EQ(p.open(), 1000000);
        ASSERT_EQ(kos_spi_bus_close(&p.bus), 0);
        uint32_t const calls = g_calls;
        EXPECT_EQ(p.open(), -KOS_EBADF);
        EXPECT_EQ(p.transfer(4u), -KOS_EBADF);
        EXPECT_EQ(kos_spi_begin(&p.dev, UNTIL), -KOS_EBADF);
        EXPECT_EQ(kos_spi_end(&p.dev), -KOS_EBADF);
        EXPECT_EQ(kos_spi_bus_close(&p.bus), 0);
        EXPECT_EQ(g_calls, calls);
    }

    TEST(SpiProxy, what_the_wire_cannot_carry_is_refused_here)
    {
        Proxy p;
        reply(4u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 4u));
        uint32_t const calls = g_calls;
        struct kos_spi_device_config cfg = {};
        cfg.hz = 1000000u;
        cfg.rsv = 1u;
        EXPECT_EQ(kos_spi_device_open(&p.dev, &p.bus, &cfg), -KOS_EINVAL);
        EXPECT_EQ(p.transfer(KOS_SPI_SERVED_LEN_MAX + 1u), -KOS_EMSGSIZE);
        EXPECT_EQ(g_calls, calls);
    }

    TEST(SpiProxy, a_chip_select_is_asked_for_by_its_name)
    {
        Proxy p;
        reply(1u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 1u));
        g_hz = 5u;
        uint8_t cs = 0u;
        ASSERT_EQ(kos_spi_cs_find(&p.bus, "selo5", &cs), 0);
        EXPECT_EQ(cs, 5u);
        EXPECT_EQ(g_ep, BUS_EP);
        struct kos_bus_req const req = sent<struct kos_bus_req>(0u);
        EXPECT_EQ(req.proto, KOS_BUS_SPI);
        EXPECT_EQ(req.op, KOS_BUS_OP_CS_FIND);
        EXPECT_EQ(std::string(g_request.begin() + sizeof(req), g_request.end()), std::string("selo5", 6u))
            << "with its final zero";

        g_rsp.status = -KOS_ENOENT;
        EXPECT_EQ(kos_spi_cs_find(&p.bus, "selo5", &cs), -KOS_ENOENT);
        EXPECT_EQ(cs, KOS_SPI_CS_NONE);
        reply(0u, static_cast<int32_t>(sizeof(struct kos_bus_rsp)));
        EXPECT_EQ(kos_spi_cs_find(&p.bus, "selo5", &cs), -KOS_EIO) << "an answer with no number";
        reply(1u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 1u));
        uint32_t const calls = g_calls;
        std::string const longest(KOS_EP_MSG_MAX - sizeof(req) - 1u, 'a');
        EXPECT_EQ(kos_spi_cs_find(&p.bus, (longest + "a").c_str(), &cs), -KOS_ENOENT);
        EXPECT_EQ(g_calls, calls) << "no message holds it";
        EXPECT_EQ(kos_spi_cs_find(&p.bus, longest.c_str(), &cs), 0);
        EXPECT_EQ(g_request.size(), static_cast<size_t>(KOS_EP_MSG_MAX));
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
        for (uint32_t const hz : {0u, 0x80000000u, 0xFFFFFFF3u})
        {
            g_hz = hz;
            EXPECT_EQ(p.open(), -KOS_EIO) << hz;
        }
        g_hz = 1000000u;
        EXPECT_EQ(p.open(), 1000000);
    }

    TEST(SpiProxy, a_refused_device_open_leaves_the_device_as_it_was)
    {
        Proxy p;
        reply(4u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 4u));
        ASSERT_EQ(p.open(), 1000000);
        g_rsp.status = -KOS_EACCES;
        ASSERT_EQ(p.open(), -KOS_EACCES);
        g_rsp.status = 0;
        EXPECT_EQ(p.transfer(4u), 0);
        EXPECT_EQ(p.dev.hz, 1000000u);
        struct kos_spi_device_config const cfg = {};
        EXPECT_EQ(kos_spi_device_open(nullptr, &p.bus, &cfg), -KOS_EINVAL);
        EXPECT_EQ(kos_spi_device_open(&p.dev, &p.bus, nullptr), -KOS_EINVAL);
    }

    TEST(SpiProxy, a_transfer_answered_short_is_an_io_error)
    {
        Proxy p;
        reply(2u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 2u));
        EXPECT_EQ(p.transfer(4u), -KOS_EIO);
        reply(4u, static_cast<int32_t>(sizeof(struct kos_bus_rsp) + 4u));
        EXPECT_EQ(p.transfer(4u), 0);
    }
}
