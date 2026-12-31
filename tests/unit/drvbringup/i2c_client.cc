// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The I2C class on a served bus, over a kos_call that answers with a service's reply: its requests say
// what the caller asked, the bytes and the count come back where the class puts them, and a reply the
// service malformed is the peer's failure, never the caller's argument.

#include <kickos/driver/i2c.h>

#include <kickos/sys.h>
#include <kickos/sys/bus.h>
#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <vector>

namespace
{
    constexpr char BUS[] = "/svc/i2c";
    constexpr kos_cap_t BUS_EP = 2;
    // Past 32 bits, so that the wire carries both words of a deadline.
    constexpr int64_t NOW = 0x500000007;
    constexpr kos_monotonic_t UNTIL = {NOW + 1000000};
    constexpr kos_monotonic_t FURTHEST = {NOW + int64_t{KOS_I2C_SERVED_DEADLINE_MAX_MS} * 1000000};

    uint32_t g_calls = 0u;
    int64_t g_until = 0;
    std::vector<unsigned char> g_request;
    // The reply, or what kos_call answers where it is not 0.
    std::vector<unsigned char> g_reply;
    int32_t g_call_rc = 0;

    void reply(int16_t status, uint16_t len, std::vector<unsigned char> const& data = {})
    {
        struct kos_bus_rsp const rsp = {status, len};
        g_reply.resize(sizeof(rsp));
        memcpy(g_reply.data(), &rsp, sizeof(rsp));
        g_reply.insert(g_reply.end(), data.begin(), data.end());
        g_call_rc = 0;
    }

    std::vector<unsigned char> rate(uint32_t hz)
    {
        std::vector<unsigned char> bytes(sizeof(hz));
        memcpy(bytes.data(), &hz, sizeof(hz));
        return bytes;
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

    class I2cProxy : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            g_calls = 0u;
            ASSERT_EQ(kos_i2c_bus_connect(&bus, BUS), 0);
            EXPECT_EQ(g_calls, 0u) << "the connect sends nothing";
            reply(0, 4u, rate(95000u));
            ASSERT_EQ(open(), 95000);
            g_calls = 0u;
        }

        int32_t open()
        {
            struct kos_i2c_device_config cfg = {};
            cfg.hz = 100000u;
            cfg.addr = 0x268u;
            cfg.mode = KOS_BUS_ADDR_10BIT;
            int32_t const rc = kos_i2c_device_open(&dev, &bus, &cfg);
            if (rc != 0)
            {
                return rc;
            }
            return static_cast<int32_t>(dev.hz); // the rate, for the cases to check
        }

        // Two bytes written, three read, one written.
        int32_t transfer(kos_monotonic_t until = UNTIL)
        {
            struct kos_bus_seg const seg[3] = {
                {2u, 0u, 0u}, {3u, KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP, 0u}, {1u, KOS_BUS_SEG_STOP, 0u}};
            return kos_i2c_transfer(&dev, seg, 3u, buf, sizeof(buf), until, &xferred);
        }

        struct kos_i2c_bus bus = {};
        struct kos_i2c_device dev = {};
        unsigned char buf[6] = {1u, 2u, 0xEEu, 0xEEu, 0xEEu, 3u};
        uint32_t xferred = 77u;
    };
}

extern "C"
{
    int64_t kickos_monotonic_now(void)
    {
        return NOW;
    }

    int32_t kos_call(kos_cap_t ep, void* msg, size_t len, size_t cap, kos_monotonic_t until)
    {
        EXPECT_EQ(ep, BUS_EP);
        g_calls++;
        g_until = until.ns;
        unsigned char* const p = static_cast<unsigned char*>(msg);
        g_request.assign(p, p + len);
        if (g_call_rc != 0)
        {
            return g_call_rc;
        }
        EXPECT_LE(g_reply.size(), cap);
        memcpy(p, g_reply.data(), g_reply.size());
        return static_cast<int32_t>(g_reply.size());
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
    if (strcmp(path, "/svc/other") == 0)
    {
        return -KOS_EACCES;
    }
    return -KOS_ENOENT;
}

namespace
{
    TEST_F(I2cProxy, a_connect_the_composition_does_not_allow_leaves_the_handle_closed)
    {
        EXPECT_EQ(kos_i2c_bus_connect(&bus, "/dev/i2c0"), -KOS_ENOENT) << "an own bus is never tried";
        EXPECT_EQ(bus.calls, nullptr);
        EXPECT_EQ(kos_i2c_bus_connect(&bus, "/svc/other"), -KOS_EACCES);
        EXPECT_EQ(kos_i2c_bus_connect(&bus, nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_i2c_bus_connect(nullptr, BUS), -KOS_EINVAL);
        EXPECT_EQ(transfer(), -KOS_EBADF);
    }

    TEST_F(I2cProxy, a_device_open_asks_for_the_rate_and_reports_the_one_answered)
    {
        reply(0, 4u, rate(95000u));
        EXPECT_EQ(open(), 95000);
        EXPECT_EQ(dev.hz, 95000u);
        ASSERT_EQ(g_request.size(), sizeof(struct kos_bus_req));
        struct kos_bus_req const req = sent<struct kos_bus_req>(0u);
        EXPECT_EQ(req.proto, KOS_BUS_I2C);
        EXPECT_EQ(req.op, KOS_BUS_OP_CONFIG);
        EXPECT_EQ(req.hz, 100000u);
        EXPECT_EQ(req.addr, 0x268u);
        EXPECT_EQ(req.mode, KOS_BUS_ADDR_10BIT);
        EXPECT_EQ(g_until, KOS_NEVER.ns);
    }

    TEST_F(I2cProxy, a_device_open_that_got_no_rate_leaves_a_closed_device)
    {
        reply(0, 4u, rate(0u));
        EXPECT_EQ(open(), -KOS_EIO);
        EXPECT_EQ(dev.bus, nullptr);
        reply(0, 4u, rate(0x80000000u));
        EXPECT_EQ(open(), -KOS_EIO);
        reply(0, 0u);
        EXPECT_EQ(open(), -KOS_EIO);
        reply(-KOS_EACCES, 0u);
        EXPECT_EQ(open(), -KOS_EACCES);
        g_call_rc = -KOS_ECONNREFUSED;
        EXPECT_EQ(open(), -KOS_ECONNREFUSED);
        EXPECT_EQ(dev.bus, nullptr);
        g_calls = 0u;
        struct kos_i2c_device_config const no_rate = {0u, 0x50u, 0u, 0u};
        EXPECT_EQ(kos_i2c_device_open(&dev, &bus, &no_rate), -KOS_EINVAL);
        EXPECT_EQ(g_calls, 0u);
    }

    TEST_F(I2cProxy, a_transfer_sends_its_setting_its_deadline_and_the_bytes_of_its_writes_alone)
    {
        reply(0, 3u, {0xA1u, 0xA2u, 0xA3u});
        EXPECT_EQ(transfer(), 6);
        EXPECT_EQ(xferred, 6u);
        EXPECT_EQ(g_until, UNTIL.ns);

        struct kos_bus_req const req = sent<struct kos_bus_req>(0u);
        EXPECT_EQ(req.proto, KOS_BUS_I2C);
        EXPECT_EQ(req.op, KOS_BUS_OP_XFER);
        EXPECT_EQ(req.nseg, 3u);
        EXPECT_EQ(req.hz, 100000u) << "the rate asked, not the one answered";
        EXPECT_EQ(req.addr, 0x268u);
        EXPECT_EQ(req.mode, KOS_BUS_ADDR_10BIT);
        EXPECT_EQ(req.device, 0u);
        EXPECT_EQ(req.word_bits, 0u);
        struct kos_bus_deadline const deadline = sent<struct kos_bus_deadline>(sizeof(req));
        EXPECT_EQ((static_cast<uint64_t>(deadline.hi) << 32) | deadline.lo, static_cast<uint64_t>(UNTIL.ns));
        size_t const segs = sizeof(req) + sizeof(deadline);
        EXPECT_EQ(sent<struct kos_bus_seg>(segs + sizeof(struct kos_bus_seg)).flags,
                  KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP);
        std::vector<unsigned char> const bytes(g_request.begin() + segs + 3u * sizeof(struct kos_bus_seg),
                                               g_request.end());
        EXPECT_EQ(bytes, (std::vector<unsigned char>{1u, 2u, 3u}));

        unsigned char const whole[6] = {1u, 2u, 0xA1u, 0xA2u, 0xA3u, 3u};
        EXPECT_EQ(memcmp(buf, whole, sizeof(whole)), 0) << "each read lands in its own segment";
    }

    TEST_F(I2cProxy, a_failed_transfer_counts_what_the_service_counted)
    {
        reply(-KOS_EIO, 1u);
        EXPECT_EQ(transfer(), -KOS_EIO);
        EXPECT_EQ(xferred, 1u);
        reply(-KOS_ENXIO, 0u);
        EXPECT_EQ(transfer(), -KOS_ENXIO);
        EXPECT_EQ(xferred, 0u);
        reply(-KOS_EIO, 7u);
        EXPECT_EQ(transfer(), -KOS_EIO);
        EXPECT_EQ(xferred, 0u) << "a count past the transfer proves nothing";
        for (int32_t const rc : {-KOS_ETIMEDOUT, -KOS_EPIPE, -KOS_ECONNREFUSED})
        {
            g_call_rc = rc;
            EXPECT_EQ(transfer(), rc);
            EXPECT_EQ(xferred, 0u);
        }
        EXPECT_EQ(buf[2], 0xEEu) << "no byte of a failed transfer is stored";
    }

    TEST_F(I2cProxy, a_reply_of_another_length_is_eio)
    {
        reply(0, 2u, {1u, 2u});
        EXPECT_EQ(transfer(), -KOS_EIO) << "fewer bytes than the reads asked";
        reply(0, 3u, {1u, 2u});
        EXPECT_EQ(transfer(), -KOS_EIO) << "a header that promises more than came";
        g_reply.resize(2u);
        EXPECT_EQ(transfer(), -KOS_EIO) << "no whole header";
        EXPECT_EQ(xferred, 0u);
    }

    TEST_F(I2cProxy, a_refused_deadline_sends_nothing)
    {
        EXPECT_EQ(transfer({NOW}), -KOS_ETIMEDOUT);
        EXPECT_EQ(transfer(KOS_POLL), -KOS_ETIMEDOUT);
        EXPECT_EQ(transfer(KOS_NEVER), -KOS_EINVAL);
        EXPECT_EQ(transfer({FURTHEST.ns + 1}), -KOS_EINVAL);
        EXPECT_EQ(xferred, 0u);
        EXPECT_EQ(g_calls, 0u);

        reply(0, 3u, {0xA1u, 0xA2u, 0xA3u});
        EXPECT_EQ(transfer(FURTHEST), 6);
        EXPECT_EQ(g_calls, 1u);

        bus = {};
        EXPECT_EQ(transfer({NOW}), -KOS_EBADF) << "a closed bus outranks the deadline";
    }

    TEST_F(I2cProxy, a_transfer_no_message_holds_sends_nothing)
    {
        unsigned char bytes[KOS_I2C_SERVED_LEN_MAX + 1] = {};
        struct kos_bus_seg seg = {sizeof(bytes), KOS_BUS_SEG_STOP, 0u};
        for (int reads = 0; reads < 2; reads++)
        {
            SCOPED_TRACE(reads);
            if (reads == 1)
            {
                seg.flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
            }
            EXPECT_EQ(kos_i2c_transfer(&dev, &seg, 1u, bytes, sizeof(bytes), UNTIL, &xferred), -KOS_EMSGSIZE);
            EXPECT_EQ(xferred, 0u);
            EXPECT_EQ(kos_i2c_transfer(&dev, &seg, 1u, bytes, sizeof(bytes), {NOW}, &xferred), -KOS_EMSGSIZE)
                << "the length outranks the deadline";
        }
        EXPECT_EQ(g_calls, 0u);
    }

    TEST_F(I2cProxy, the_longest_transfer_fills_one_message)
    {
        unsigned char bytes[KOS_I2C_SERVED_LEN_MAX] = {};
        struct kos_bus_seg seg[KOS_I2C_SEG_MAX] = {};
        seg[0].len = KOS_I2C_SERVED_LEN_MAX;
        seg[KOS_I2C_SEG_MAX - 1].flags = KOS_BUS_SEG_STOP;
        reply(0, 0u);
        EXPECT_EQ(kos_i2c_transfer(&dev, seg, KOS_I2C_SEG_MAX, bytes, sizeof(bytes), UNTIL, &xferred),
                  KOS_I2C_SERVED_LEN_MAX);
        EXPECT_EQ(g_request.size(), static_cast<size_t>(KOS_EP_MSG_MAX));
    }

    TEST_F(I2cProxy, a_close_sends_nothing_and_closes_the_handle)
    {
        EXPECT_EQ(kos_i2c_bus_close(&bus), 0);
        EXPECT_EQ(kos_i2c_bus_close(&bus), 0);
        EXPECT_EQ(transfer(), -KOS_EBADF);
        EXPECT_EQ(g_calls, 0u);
    }
}
