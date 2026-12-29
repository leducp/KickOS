// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI service's handling of a request and its loop, over a mock of the class and a scripted receive:
// whose chip select a request may name, whose setting it is clocked with, and who has the bus while a
// client holds it.

#include <kickos/sys/spi_service.h>

#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <deque>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

namespace spi = kickos::spi;

namespace
{
    constexpr uint32_t client(uint32_t number, uint32_t selects)
    {
        return selects | (number << KOS_BADGE_SELECT_BITS) | KOS_RIGHT_TRANSFER;
    }

    // Two clients of chip select 0, the second of 1 and of none too.
    constexpr uint32_t A = client(1u, 1u << 0);
    constexpr uint32_t B = client(2u, (1u << 0) | (1u << 1) | (1u << KOS_SPI_CS_NONE));

    struct kos_spi_bus g_bus;
    std::vector<std::string> g_calls;
    int64_t g_now = 0;
    int32_t g_transfer_rc = 0;
    int32_t g_begin_rc = 0;
    int64_t g_transfer_ns = 0; // how long a transfer takes

    using Calls = std::vector<std::string>;

    kos_monotonic_t in_ms(int64_t ms)
    {
        return kos_monotonic_t{g_now + ms * 1000000};
    }

    std::string named(char const* call, struct kos_spi_device const* d)
    {
        return std::string(call) + " cs" + std::to_string(d->cs) + " at " + std::to_string(d->hz);
    }

    // What one pass of the loop receives, where the script has one: a request, or the expiry of the wait.
    struct Arrival
    {
        uint32_t badge;
        std::vector<unsigned char> request;
        int64_t at = 0; // when it comes, 0 for at once
    };

    struct Pass
    {
        kos_cap_t ep;
        int64_t until;
        int16_t replied; // the status of the reply it sent, 1 for none
    };

    // By endpoint, as the kernel queues them.
    std::deque<Arrival> g_queue[2];
    std::vector<Pass> g_passes;
    // The pass, from 1, whose reply the client's buffer refuses, 0 for none.
    size_t g_refused_reply = 0u;
    // More than any script needs. A loop that never ends would fill the memory of the machine.
    constexpr size_t PASSES_MAX = 32u;
}

extern "C"
{
    int32_t kos_spi_device_open(struct kos_spi_device* d, struct kos_spi_bus* b,
                                struct kos_spi_device_config const* cfg)
    {
        if (cfg->hz == 0u)
        {
            return -KOS_EINVAL;
        }
        *d = {};
        d->bus = b;
        d->hz = cfg->hz;
        d->cs = cfg->cs;
        d->mode = cfg->mode;
        d->word_bits = cfg->word_bits;
        return static_cast<int32_t>(cfg->hz);
    }

    int32_t kos_spi_transfer(struct kos_spi_device* d, struct kos_bus_seg const* seg,
                             uint8_t nseg, unsigned char* buf, uint32_t len)
    {
        int32_t const bad = kos_spi_seg_check(seg, nseg, len);
        if (bad != 0)
        {
            return bad;
        }
        g_calls.push_back(named("transfer", d));
        g_now += g_transfer_ns;
        if (g_transfer_rc < 0)
        {
            return g_transfer_rc;
        }
        memset(buf, d->word_bits, len);
        return static_cast<int32_t>(len);
    }

    int32_t kos_spi_begin(struct kos_spi_device* d, kos_monotonic_t until)
    {
        if (until.ns > g_now + int64_t{KOS_SPI_DEADLINE_MAX_MS} * 1000000)
        {
            return -KOS_EINVAL;
        }
        if (until.ns <= g_now)
        {
            return -KOS_ETIMEDOUT;
        }
        if (g_begin_rc != 0)
        {
            return g_begin_rc;
        }
        g_calls.push_back(named("begin", d));
        return 0;
    }

    int32_t kos_spi_end(struct kos_spi_device* d)
    {
        g_calls.push_back(named("end", d));
        return 0;
    }

    int64_t kickos_monotonic_now(void)
    {
        return g_now;
    }

    // Takes a message before it looks at the deadline, as the kernel does.
    int32_t kos_reply_recv(kos_reply_t reply_to, void* buf, uintptr_t, struct kos_reply_recv_opts* opts)
    {
        Pass pass = {opts->ep, opts->until.ns, 1};
        if (reply_to != KOS_REPLY_NONE)
        {
            struct kos_bus_rsp rsp;
            memcpy(&rsp, buf, sizeof(rsp));
            pass.replied = rsp.status;
        }
        g_passes.push_back(pass);
        if (g_passes.size() > PASSES_MAX)
        {
            fprintf(stderr, "the service loop never ends: %zu receives\n", g_passes.size());
            fflush(stderr);
            _Exit(1);
        }
        if (g_passes.size() == g_refused_reply)
        {
            return -KOS_EFAULT;
        }
        std::deque<Arrival>& queue = g_queue[opts->ep - spi::KOS_SPI_CAP_EP];
        if (queue.empty() or queue.front().at > opts->until.ns)
        {
            if (opts->until.ns == KOS_NEVER.ns)
            {
                return -KOS_ECANCELED;
            }
            g_now = opts->until.ns;
            return -KOS_ETIMEDOUT;
        }
        Arrival const got = queue.front();
        queue.pop_front();
        g_now = std::max(g_now, got.at);
        memcpy(buf, got.request.data(), got.request.size());
        opts->info.badge = got.badge;
        opts->info.reply_to = 77u;
        return static_cast<int32_t>(got.request.size());
    }
}

namespace
{
    struct Setting
    {
        uint8_t cs = 0u;
        uint32_t hz = 1000000u;
        uint8_t mode = 0u;
        uint8_t word_bits = 8u;
    };

    // `until` is a BEGIN's alone, and `len` a transfer's.
    std::vector<unsigned char> request(uint8_t op, Setting const& s, kos_monotonic_t until = {}, size_t len = 0u)
    {
        struct kos_bus_req req = {};
        req.proto = KOS_BUS_SPI;
        req.op = op;
        req.device = s.cs;
        req.hz = s.hz;
        req.mode = s.mode;
        req.word_bits = s.word_bits;
        std::vector<unsigned char> out(sizeof(req));
        if (op == KOS_BUS_OP_BEGIN)
        {
            struct kos_bus_deadline const deadline = {
                static_cast<uint32_t>(until.ns), static_cast<uint32_t>(static_cast<uint64_t>(until.ns) >> 32)};
            out.resize(sizeof(req) + sizeof(deadline));
            memcpy(out.data() + sizeof(req), &deadline, sizeof(deadline));
        }
        if (op == KOS_BUS_OP_XFER)
        {
            req.nseg = 1u;
            struct kos_bus_seg const seg = {static_cast<uint16_t>(len), 0u, 0u};
            out.resize(sizeof(req) + sizeof(seg) + len);
            memcpy(out.data() + sizeof(req), &seg, sizeof(seg));
        }
        memcpy(out.data(), &req, sizeof(req));
        return out;
    }

    struct SpiServe : ::testing::Test
    {
        spi::Hold hold;
        unsigned char msg[KOS_EP_MSG_MAX];

        void SetUp() override
        {
            g_bus = {};
            g_calls.clear();
            g_now = 0x300000000;
            g_transfer_rc = 0;
            g_begin_rc = 0;
            g_transfer_ns = 0;
            g_queue[0].clear();
            g_queue[1].clear();
            g_passes.clear();
            g_refused_reply = 0u;
        }

        // The status the service answers, or the bytes that follow it.
        int32_t serve(uint32_t badge, std::vector<unsigned char> const& sent)
        {
            memcpy(msg, sent.data(), sent.size());
            size_t const n = spi::serve_one(&g_bus, hold, badge, msg, sent.size());
            struct kos_bus_rsp rsp;
            memcpy(&rsp, msg, sizeof(rsp));
            EXPECT_EQ(n, sizeof(rsp) + rsp.len);
            if (rsp.status < 0)
            {
                EXPECT_EQ(rsp.len, 0u);
                return rsp.status;
            }
            return rsp.len;
        }

        int32_t xfer(uint32_t badge, Setting const& s = {}, size_t len = 2u)
        {
            return serve(badge, request(KOS_BUS_OP_XFER, s, {}, len));
        }

        int32_t begin(uint32_t badge, Setting const& s = {})
        {
            return serve(badge, request(KOS_BUS_OP_BEGIN, s, in_ms(500)));
        }

        int32_t end(uint32_t badge, Setting const& s = {})
        {
            return serve(badge, request(KOS_BUS_OP_END, s));
        }
    };

    TEST_F(SpiServe, two_clients_of_one_chip_select_are_each_clocked_with_their_own_setting)
    {
        EXPECT_EQ(xfer(A, {0u, 1000000u, 0u, 8u}), 2);
        EXPECT_EQ(msg[sizeof(struct kos_bus_rsp)], 8u);
        EXPECT_EQ(xfer(B, {0u, 400000u, 3u, 7u}), 2);
        EXPECT_EQ(msg[sizeof(struct kos_bus_rsp)], 7u);
        EXPECT_EQ(xfer(A, {0u, 1000000u, 0u, 8u}), 2);
        EXPECT_EQ(g_calls, (Calls{"transfer cs0 at 1000000", "transfer cs0 at 400000", "transfer cs0 at 1000000"}));
    }

    TEST_F(SpiServe, a_config_answers_the_rate_and_touches_nothing)
    {
        ASSERT_EQ(serve(A, request(KOS_BUS_OP_CONFIG, {})), 4);
        uint32_t hz = 0u;
        memcpy(&hz, msg + sizeof(struct kos_bus_rsp), sizeof(hz));
        EXPECT_EQ(hz, 1000000u);
        EXPECT_EQ(serve(A, request(KOS_BUS_OP_CONFIG, {0u, 0u})), -KOS_EINVAL) << "the engine's refusal";
        EXPECT_TRUE(g_calls.empty());
    }

    TEST_F(SpiServe, a_chip_select_outside_the_badge_is_refused_for_every_op)
    {
        for (uint8_t const cs : {uint8_t{1u}, uint8_t{KOS_SPI_CS_NONE}, uint8_t{16u}, uint8_t{31u}, uint8_t{255u}})
        {
            for (uint8_t const op : {KOS_BUS_OP_XFER, KOS_BUS_OP_CONFIG, KOS_BUS_OP_BEGIN, KOS_BUS_OP_END})
            {
                EXPECT_EQ(serve(A, request(op, {cs}, in_ms(10), 2u)), -KOS_EACCES) << int{cs} << " op " << int{op};
            }
        }
        EXPECT_TRUE(g_calls.empty()) << "a refused chip select reached the bus";
        EXPECT_EQ(xfer(B, {1u}), 2) << "the control";
        EXPECT_EQ(xfer(B, {KOS_SPI_CS_NONE}), 2);
    }

    TEST_F(SpiServe, a_client_without_the_right_or_a_badge_does_nothing)
    {
        for (uint32_t const badge : {A & ~uint32_t{KOS_RIGHT_TRANSFER}, uint32_t{KOS_BADGE_NONE}})
        {
            EXPECT_EQ(xfer(badge), -KOS_EACCES);
            EXPECT_EQ(begin(badge), -KOS_EACCES);
            EXPECT_EQ(serve(badge, request(KOS_BUS_OP_CONFIG, {})), -KOS_EACCES);
        }
        EXPECT_TRUE(g_calls.empty());
    }

    // Served, it would clock out what the service's buffer still held of another client.
    TEST_F(SpiServe, a_segment_longer_than_its_message_is_refused_before_the_bus)
    {
        std::vector<unsigned char> sent = request(KOS_BUS_OP_XFER, {}, {}, 4u);
        sent.pop_back();
        EXPECT_EQ(serve(A, sent), -KOS_EINVAL);
        sent.resize(sizeof(struct kos_bus_req));
        EXPECT_EQ(serve(A, sent), -KOS_EINVAL);
        sent.pop_back();
        EXPECT_EQ(serve(A, sent), -KOS_EINVAL);
        EXPECT_TRUE(g_calls.empty());
        EXPECT_EQ(xfer(A, {}, KOS_SPI_XFER_MAX), KOS_SPI_XFER_MAX) << "the control: the longest is served";
    }

    TEST_F(SpiServe, a_begin_that_arrives_past_its_deadline_holds_nothing)
    {
        std::vector<unsigned char> const sent = request(KOS_BUS_OP_BEGIN, {}, in_ms(10));
        g_now += 10 * 1000000;
        EXPECT_EQ(serve(A, sent), -KOS_ETIMEDOUT);
        EXPECT_FALSE(hold.active());
        EXPECT_TRUE(g_calls.empty());
        EXPECT_EQ(xfer(B), 2) << "the bus is the next client's";
    }

    // Served, it would take the rest from what the buffer still held of an earlier one.
    TEST_F(SpiServe, a_begin_with_no_whole_deadline_is_refused)
    {
        ASSERT_EQ(begin(A), 0);
        ASSERT_EQ(end(A), 0);
        g_calls.clear();
        std::vector<unsigned char> sent = request(KOS_BUS_OP_BEGIN, {}, in_ms(500));
        sent.pop_back();
        EXPECT_EQ(serve(A, sent), -KOS_EINVAL);
        EXPECT_FALSE(hold.active());
        EXPECT_TRUE(g_calls.empty());
    }

    TEST_F(SpiServe, the_holder_s_transfers_run_on_the_device_of_its_begin)
    {
        ASSERT_EQ(begin(B, {1u, 400000u}), 0);
        EXPECT_TRUE(hold.active());
        EXPECT_EQ(xfer(B, {1u, 400000u}), 2);
        EXPECT_EQ(end(B, {1u, 400000u}), 0);
        EXPECT_FALSE(hold.active());
        EXPECT_EQ(g_calls, (Calls{"begin cs1 at 400000", "transfer cs1 at 400000", "end cs1 at 400000"}));
    }

    // Only a client that keeps to no rule of the class sends these.
    TEST_F(SpiServe, a_client_that_does_not_hold_the_bus_is_eperm_and_the_holder_goes_on)
    {
        ASSERT_EQ(begin(A), 0);
        g_calls.clear();
        EXPECT_EQ(xfer(B), -KOS_EPERM);
        EXPECT_EQ(end(B), -KOS_EPERM);
        EXPECT_EQ(begin(B), -KOS_EPERM);
        EXPECT_EQ(xfer(client(3u, 1u << 0)), -KOS_EPERM) << "its chip select and its rights are the holder's";
        EXPECT_TRUE(g_calls.empty());
        EXPECT_TRUE(hold.active());
        EXPECT_EQ(xfer(A), 2);
    }

    TEST_F(SpiServe, a_malformed_request_of_the_holder_ends_its_transaction)
    {
        ASSERT_EQ(begin(B), 0);
        EXPECT_EQ(serve(B, request(KOS_BUS_OP_CONFIG, {})), -KOS_EINVAL);
        EXPECT_FALSE(hold.active());
        ASSERT_EQ(begin(B), 0);
        EXPECT_EQ(serve(B, {0u}), -KOS_EINVAL);
        EXPECT_FALSE(hold.active());
    }

    // The class refuses another device before it sends, so only a client that goes round it does this.
    TEST_F(SpiServe, the_holder_is_clocked_on_the_device_of_its_begin_whatever_it_names)
    {
        ASSERT_EQ(begin(B, {0u, 1000000u}), 0);
        EXPECT_EQ(xfer(B, {1u, 400000u, 3u, 7u}), 2);
        EXPECT_EQ(g_calls.back(), "transfer cs0 at 1000000");
        EXPECT_EQ(xfer(B, {2u, 400000u}), -KOS_EACCES) << "and never reaches a chip select outside its badge";
        EXPECT_FALSE(hold.active());
    }

    TEST_F(SpiServe, a_failed_transfer_of_the_holder_frees_the_bus)
    {
        ASSERT_EQ(begin(A), 0);
        g_transfer_rc = -KOS_EIO;
        EXPECT_EQ(xfer(A), -KOS_EIO);
        EXPECT_FALSE(hold.active());
        EXPECT_EQ(g_calls.back(), "end cs0 at 1000000");
    }

    TEST_F(SpiServe, a_refused_begin_and_an_end_of_nothing_hold_nothing)
    {
        g_begin_rc = -KOS_EIO;
        EXPECT_EQ(begin(A), -KOS_EIO);
        EXPECT_FALSE(hold.active());
        g_begin_rc = 0;
        EXPECT_EQ(serve(A, request(KOS_BUS_OP_BEGIN, {}, in_ms(KOS_SPI_DEADLINE_MAX_MS + 1))), -KOS_EINVAL);
        EXPECT_FALSE(hold.active());
        EXPECT_EQ(end(A), -KOS_EPERM);
        EXPECT_TRUE(g_calls.empty());
    }

    TEST_F(SpiServe, the_loop_takes_the_holder_alone_until_its_end)
    {
        int64_t const until = in_ms(500).ns;
        g_queue[0] = {{A, request(KOS_BUS_OP_BEGIN, {}, in_ms(500))}, {B, request(KOS_BUS_OP_XFER, {1u}, {}, 1u)}};
        g_queue[1] = {{B, request(KOS_BUS_OP_XFER, {}, {}, 1u)},
                      {A, request(KOS_BUS_OP_XFER, {}, {}, 1u)},
                      {A, request(KOS_BUS_OP_END, {})}};
        EXPECT_EQ(spi::serve_loop(&g_bus), -KOS_ECANCELED);
        EXPECT_EQ(g_calls, (Calls{"begin cs0 at 1000000", "transfer cs0 at 1000000", "end cs0 at 1000000",
                                  "transfer cs1 at 1000000"}));
        kos_cap_t const eps[] = {spi::KOS_SPI_CAP_EP, spi::KOS_SPI_CAP_HOLD, spi::KOS_SPI_CAP_HOLD,
                                 spi::KOS_SPI_CAP_HOLD, spi::KOS_SPI_CAP_EP, spi::KOS_SPI_CAP_EP};
        int16_t const replied[] = {1, 0, -KOS_EPERM, 0, 0, 0};
        ASSERT_EQ(g_passes.size(), 6u);
        for (size_t i = 0; i < g_passes.size(); i++)
        {
            EXPECT_EQ(g_passes[i].ep, eps[i]) << i;
            EXPECT_EQ(g_passes[i].replied, replied[i]) << i;
            int64_t want = KOS_NEVER.ns;
            if (eps[i] == spi::KOS_SPI_CAP_HOLD)
            {
                want = until;
            }
            EXPECT_EQ(g_passes[i].until, want) << i;
        }
    }

    TEST_F(SpiServe, a_silent_holder_loses_the_bus_at_its_deadline)
    {
        int64_t const until = in_ms(500).ns;
        g_queue[0] = {{A, request(KOS_BUS_OP_BEGIN, {}, in_ms(500))}, {B, request(KOS_BUS_OP_XFER, {1u}, {}, 1u)}};
        EXPECT_EQ(spi::serve_loop(&g_bus), -KOS_ECANCELED);
        EXPECT_EQ(g_calls, (Calls{"begin cs0 at 1000000", "end cs0 at 1000000", "transfer cs1 at 1000000"}));
        EXPECT_EQ(g_now, until);
    }

    TEST_F(SpiServe, a_transfer_running_at_the_deadline_ends_and_then_the_bus_is_free)
    {
        int64_t const until = in_ms(500).ns;
        g_transfer_ns = 20 * 1000000;
        g_queue[0] = {{A, request(KOS_BUS_OP_BEGIN, {}, in_ms(500))}, {B, request(KOS_BUS_OP_XFER, {1u}, {}, 1u)}};
        g_queue[1] = {{A, request(KOS_BUS_OP_XFER, {}, {}, 1u), until - 1},
                      {A, request(KOS_BUS_OP_XFER, {}, {}, 1u)}};
        EXPECT_EQ(spi::serve_loop(&g_bus), -KOS_ECANCELED);
        EXPECT_EQ(g_calls, (Calls{"begin cs0 at 1000000", "transfer cs0 at 1000000", "end cs0 at 1000000",
                                  "transfer cs1 at 1000000"}));
        EXPECT_EQ(g_now, until - 1 + 2 * g_transfer_ns) << "one transfer past the deadline, then the other client's";
        EXPECT_EQ(g_queue[1].size(), 1u) << "and no second one of the holder";
    }

    // The client never learns that it holds the bus, and nobody waits for it past the deadline it asked for.
    TEST_F(SpiServe, a_begin_whose_reply_is_refused_holds_the_bus_to_its_deadline)
    {
        int64_t const until = in_ms(500).ns;
        g_queue[0] = {{A, request(KOS_BUS_OP_BEGIN, {}, in_ms(500))}, {B, request(KOS_BUS_OP_XFER, {1u}, {}, 1u)}};
        g_refused_reply = 2u;
        EXPECT_EQ(spi::serve_loop(&g_bus), -KOS_ECANCELED);
        EXPECT_EQ(g_calls, (Calls{"begin cs0 at 1000000", "end cs0 at 1000000", "transfer cs1 at 1000000"}));
        EXPECT_EQ(g_now, until);
    }

    // The receive takes a message that is there before it looks at its deadline.
    TEST_F(SpiServe, requests_queued_on_the_hold_endpoint_do_not_put_the_deadline_off)
    {
        int64_t const until = in_ms(500).ns;
        g_queue[0] = {{A, request(KOS_BUS_OP_BEGIN, {}, in_ms(500))}};
        g_queue[1] = {{B, request(KOS_BUS_OP_XFER, {}, {}, 1u), until},
                      {B, request(KOS_BUS_OP_XFER, {}, {}, 1u)},
                      {B, request(KOS_BUS_OP_XFER, {}, {}, 1u)}};
        EXPECT_EQ(spi::serve_loop(&g_bus), -KOS_ECANCELED);
        EXPECT_EQ(g_calls, (Calls{"begin cs0 at 1000000", "end cs0 at 1000000"}));
        EXPECT_EQ(g_queue[1].size(), 2u) << "the loop is back on the first endpoint";
    }

    TEST(BusRights, an_i2c_transfer_needs_write_for_a_write_segment_and_read_for_a_read_one)
    {
        struct kos_bus_req req = {};
        req.proto = KOS_BUS_I2C;
        req.op = KOS_BUS_OP_XFER;
        req.nseg = 2u;
        struct kos_bus_seg const write_read[2] = {{1u, 0u, 0u}, {2u, KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP, 0u}};
        struct kos_bus_seg const read_only[1] = {{2u, KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP, 0u}};
        uint32_t const needed = kickos::bus::request_rights(req, write_read, 2u);
        EXPECT_EQ(needed, static_cast<uint32_t>(KOS_RIGHT_WRITE | KOS_RIGHT_READ));
        EXPECT_FALSE(kos_badge_grants(1u | KOS_RIGHT_READ, needed)) << "a read-only client wrote a register";
        EXPECT_TRUE(kos_badge_grants(1u | KOS_RIGHT_READ, kickos::bus::request_rights(req, read_only, 1u)));
        req.op = KOS_BUS_OP_CONFIG;
        uint32_t const config = kickos::bus::request_rights(req, nullptr, 0u);
        EXPECT_FALSE(kos_badge_grants(1u | KOS_RIGHT_READ | KOS_RIGHT_WRITE, config))
            << "a client without `config` set a profile";
    }
}
