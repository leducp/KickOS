// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The i2c program against a scripted kernel and a bus in software: which address and which segments a
// request may name, whose setting it runs with, how long it may last, where its bytes go, and what the
// program does with a bus a device holds. A receive past the script's end ends the run.

#include <kickos/driver/i2c.h>
#include <kickos/driver/i2c_calls.h>
#include <kickos/sys.h>
#include <kickos/sys/bus.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/request.h>
#include <kickos/sys/rights.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <deque>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

int i2c_main(int argc, char** argv);

namespace
{
    constexpr kos_cap_t SERVED = 0x41;
    constexpr int64_t MS = 1000000;
    constexpr int64_t START = 0x300000000; // past 32 bits, so that a deadline cut to a word shows

    constexpr uint16_t ADDRESSES[] = {0x68u, 0x1Eu, 0x268u};

    constexpr uint32_t WRITE = KOS_RIGHT_WRITE;
    constexpr uint32_t READ = KOS_RIGHT_READ;

    constexpr uint32_t client(uint32_t number, uint32_t places, uint32_t rights)
    {
        return places | (number << KOS_BADGE_SELECT_BITS) | rights;
    }

    // One of 0x68, and one of 0x1E and of 0x268.
    constexpr uint32_t A = client(1u, 1u << 0, WRITE | READ);
    constexpr uint32_t B = client(2u, (1u << 1) | (1u << 2), WRITE | READ);

    constexpr struct kos_bus_seg W(uint16_t len, bool stop = false)
    {
        if (stop)
        {
            return {len, KOS_BUS_SEG_STOP, 0u};
        }
        return {len, 0u, 0u};
    }

    constexpr struct kos_bus_seg R(uint16_t len, bool stop = true)
    {
        if (stop)
        {
            return {len, KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP, 0u};
        }
        return {len, KOS_BUS_SEG_RD, 0u};
    }

    using Bytes = std::vector<unsigned char>;
    using Segments = std::vector<struct kos_bus_seg>;
    using Calls = std::vector<std::string>;
    using Statuses = std::vector<int32_t>;

    struct Done
    {
    };
    struct Exited
    {
        int status;
    };

    struct Arrival
    {
        uint32_t badge;
        Bytes request;
        int64_t at = 0;     // when it is taken, 0 for at once
        bool plain = false; // a send, which wants no reply
    };

    struct Model
    {
        std::deque<Arrival> script;
        size_t receives = 0u;
        std::vector<Bytes> replies;
        // Of the bus and of the answers, in the order they came.
        Calls calls;
        int64_t now = START;
        std::deque<int32_t> open_rcs; // of the opens to come, 0 past the last
        std::deque<int32_t> transfer_rcs;
        uint32_t counted = 0u; // what a failed transfer counts
        Bytes written;         // by the last transfer
        kos_monotonic_t until = {};
        size_t refused_receive = 0u; // the receive, from 1, that answers `refusal`, 0 for none
        int32_t refusal = 0;
        int status = -1; // of its exit
    };
    Model g;
    // More than any script needs. A loop that never ends would fill the memory of the machine.
    constexpr size_t RECEIVES_MAX = 32u;

    int32_t next(std::deque<int32_t>& rcs)
    {
        if (rcs.empty())
        {
            return 0;
        }
        int32_t const rc = rcs.front();
        rcs.pop_front();
        return rc;
    }

    int32_t device_open(struct kos_i2c_device* d, struct kos_i2c_bus* b, struct kos_i2c_device_config const* cfg)
    {
        int32_t const bad = kos_i2c_device_cfg_check(cfg, KOS_I2C_ENGINE_ADDR_10BIT);
        if (bad != 0)
        {
            return bad;
        }
        d->bus = b;
        d->hz = cfg->hz - 1u;
        d->addr = cfg->addr;
        d->mode = cfg->mode;
        return static_cast<int32_t>(d->hz);
    }

    // A read answers 0xA0, 0xA1 and so on through the whole list.
    int32_t transfer(struct kos_i2c_device* d, struct kos_bus_seg const* seg, uint8_t nseg, unsigned char* buf,
                     uint32_t len, kos_monotonic_t until, uint32_t* xferred)
    {
        char name[32];
        snprintf(name, sizeof(name), "0x%x/%u at %u", d->addr, static_cast<unsigned>(d->mode),
                 static_cast<unsigned>(d->hz));
        g.calls.push_back(name);
        g.until = until;
        int32_t const rc = next(g.transfer_rcs);
        g.written.clear();
        unsigned char answer = 0xA0u;
        for (uint8_t i = 0u; i < nseg; i++)
        {
            for (uint16_t k = 0u; k < seg[i].len; k++)
            {
                if ((seg[i].flags & KOS_BUS_SEG_RD) != 0u)
                {
                    *buf = answer;
                    answer++;
                }
                else
                {
                    g.written.push_back(*buf);
                }
                buf++;
            }
        }
        if (rc != 0)
        {
            *xferred = g.counted;
            return rc;
        }
        *xferred = len;
        return static_cast<int32_t>(len);
    }

    int32_t bus_close(struct kos_i2c_bus*)
    {
        g.calls.push_back("close");
        return 0;
    }

    constexpr struct kos_i2c_calls ENGINE = {
        .served = false,
        .device_open = device_open,
        .transfer = transfer,
        .bus_close = bus_close,
    };

    void answered(void const* buf, size_t len)
    {
        unsigned char const* const p = static_cast<unsigned char const*>(buf);
        g.replies.emplace_back(p, p + len);
        g.calls.push_back("answer");
    }
}

extern "C"
{
    [[noreturn]] void kos_thread_exit(int)
    {
        throw Done();
    }

    [[noreturn]] void __wrap_exit(int status)
    {
        throw Exited{status};
    }

    int kos_find_served(char const* name, kos_cap_t* out)
    {
        EXPECT_STREQ(name, "/svc/i2c");
        *out = SERVED;
        return 0;
    }

    int kos_find_addresses(char const* name, uint16_t const** out, uint32_t* count)
    {
        EXPECT_STREQ(name, "/svc/i2c");
        *out = ADDRESSES;
        *count = 3u;
        return 0;
    }

    int32_t kos_i2c_bus_open(struct kos_i2c_bus* b, char const* name, struct kos_i2c_bus_config const* cfg)
    {
        EXPECT_STREQ(name, "/dev/i2c1");
        EXPECT_EQ(b->calls, nullptr) << "a bus opened over an open handle";
        g.calls.push_back("open");
        EXPECT_EQ(cfg, nullptr) << "the open finds the event of the bus itself";
        *b = {};
        int32_t const rc = next(g.open_rcs);
        if (rc == 0)
        {
            b->calls = &ENGINE;
        }
        return rc;
    }

    int64_t kickos_monotonic_now(void)
    {
        return g.now;
    }

    int kos_reply(kos_reply_t reply_to, void const* buf, size_t len)
    {
        EXPECT_EQ(reply_to, 77u);
        answered(buf, len);
        return 0;
    }

    int kos_reply_recv(kos_reply_t reply_to, void* buf, size_t reply_len, size_t recv_cap, struct kos_recv* r)
    {
        EXPECT_EQ(r->ep, SERVED);
        EXPECT_EQ(r->until.ns, kos_monotonic_t(KOS_NEVER).ns);
        g.receives++;
        if (g.receives > RECEIVES_MAX or g.calls.size() > 8u * RECEIVES_MAX)
        {
            fprintf(stderr, "the program's loop never ends: %zu receives\n", g.receives);
            fflush(stderr);
            _Exit(1);
        }
        if (g.receives == g.refused_receive)
        {
            return g.refusal;
        }
        if (reply_to != KOS_REPLY_NONE)
        {
            answered(buf, reply_len);
        }
        if (g.script.empty())
        {
            throw Done{};
        }
        Arrival const got = g.script.front();
        g.script.pop_front();
        if (got.at > g.now)
        {
            g.now = got.at;
        }
        EXPECT_LE(got.request.size(), recv_cap);
        std::copy(got.request.begin(), got.request.end(), static_cast<unsigned char*>(buf));
        r->badge = got.badge;
        r->len = static_cast<uint32_t>(got.request.size());
        r->message = 1u;
        r->reply_to = 77u;
        if (got.plain)
        {
            r->reply_to = KOS_REPLY_NONE;
        }
        return 0;
    }
}

namespace
{
    struct Setting
    {
        uint16_t addr = 0x68u;
        uint8_t mode = 0u;
        uint32_t hz = 100000u;
    };

    struct kos_bus_req header(uint8_t op, Setting const& s)
    {
        struct kos_bus_req req = {};
        req.proto = KOS_BUS_I2C;
        req.op = op;
        req.hz = s.hz;
        req.addr = s.addr;
        req.mode = s.mode;
        return req;
    }

    template <typename T>
    void append(Bytes& out, T const& value)
    {
        unsigned char const* const p = reinterpret_cast<unsigned char const*>(&value);
        out.insert(out.end(), p, p + sizeof(value));
    }

    // `bytes` are those of the segments that write.
    Bytes transfer_request(Setting const& s, Segments const& segments, Bytes const& bytes, int64_t ms = 10)
    {
        struct kos_bus_req req = header(KOS_BUS_OP_XFER, s);
        req.nseg = static_cast<uint8_t>(segments.size());
        kos_monotonic_t const until = {START + ms * MS};
        Bytes out;
        append(out, req);
        append(out, until);
        for (struct kos_bus_seg const& seg : segments)
        {
            append(out, seg);
        }
        out.insert(out.end(), bytes.begin(), bytes.end());
        return out;
    }

    Arrival writes(uint32_t badge, Setting const& s = {})
    {
        return {badge, transfer_request(s, {W(2u, true)}, {1u, 2u})};
    }

    Arrival config(uint32_t badge, Setting const& s = {})
    {
        Bytes out;
        append(out, header(KOS_BUS_OP_CONFIG, s));
        return {badge, out};
    }

    // Its exit status, or -1 where the script ended the run.
    int run_program(std::vector<char const*> args)
    {
        args.insert(args.begin(), "sensors");
        std::vector<char*> argv;
        for (char const* a : args)
        {
            argv.push_back(const_cast<char*>(a));
        }
        argv.push_back(nullptr);
        try
        {
            g.status = i2c_main(static_cast<int>(args.size()), argv.data());
        }
        catch (Exited const& e)
        {
            g.status = e.status;
        }
        catch (Done const&)
        {
        }
        return g.status;
    }

    int run(std::deque<Arrival> script)
    {
        g.script = std::move(script);
        return run_program({"/dev/i2c1", "/svc/i2c"});
    }

    int32_t result(size_t i)
    {
        int32_t out = 0;
        EXPECT_LT(i, g.replies.size());
        if (i < g.replies.size())
        {
            EXPECT_GE(g.replies[i].size(), sizeof(out));
            memcpy(&out, g.replies[i].data(), sizeof(out));
        }
        return out;
    }

    // Each answer's refusal, or 0.
    Statuses statuses()
    {
        Statuses out;
        for (size_t i = 0u; i < g.replies.size(); i++)
        {
            out.push_back(std::min(result(i), 0));
        }
        return out;
    }

    Bytes data(size_t i)
    {
        return Bytes(g.replies.at(i).begin() + KOS_ANSWER_DATA, g.replies.at(i).end());
    }

    class I2cProgram : public ::testing::Test
    {
    protected:
        void SetUp() override { g = Model(); }
    };

    TEST_F(I2cProgram, each_request_runs_with_the_address_and_the_rate_it_carries)
    {
        EXPECT_EQ(run({writes(A), writes(B, {0x1Eu, 0u, 400000u}),
                       writes(B, {0x268u, KOS_BUS_ADDR_10BIT, 50000u}), writes(A, {0x68u, 0u, 200000u})}),
                  -1);
        EXPECT_EQ(statuses(), (Statuses{0, 0, 0, 0}));
        EXPECT_EQ(g.calls, (Calls{"open", "0x68/0 at 99999", "answer", "0x1e/0 at 399999", "answer",
                                  "0x268/1 at 49999", "answer", "0x68/0 at 199999", "answer"}));
    }

    TEST_F(I2cProgram, an_address_outside_the_badge_is_refused_for_both_ops)
    {
        EXPECT_EQ(run({writes(A, {0x1Eu}), config(A, {0x1Eu}), writes(B, {0x68u}), writes(A, {0x50u}),
                       config(A, {0x50u}),
                       writes(A, {0x68u, KOS_BUS_ADDR_10BIT}), // another device, though the number is A's
                       writes(B, {0x268u, 0u})}),
                  -1);
        EXPECT_EQ(statuses(), Statuses(7u, -KOS_EACCES));
        EXPECT_EQ(g.calls, (Calls{"open", "answer", "answer", "answer", "answer", "answer", "answer", "answer"}));
    }

    TEST_F(I2cProgram, a_segment_needs_the_right_of_its_direction)
    {
        uint32_t const reader = client(3u, 1u, READ);
        uint32_t const writer = client(4u, 1u, WRITE);
        uint32_t const nothing = client(5u, 1u, 0u);
        Bytes const both = transfer_request({}, {W(1u), R(2u)}, {9u});
        Bytes const read = transfer_request({}, {R(2u)}, {});
        Bytes const probe = transfer_request({}, {W(0u, true)}, {});
        EXPECT_EQ(run({{reader, both}, {writer, both}, {A, both}, {reader, read}, {writer, read}, {reader, probe},
                       {writer, probe}, {nothing, read}}),
                  -1);
        EXPECT_EQ(statuses(), (Statuses{-KOS_EACCES, -KOS_EACCES, 0, 0, -KOS_EACCES, -KOS_EACCES, 0, -KOS_EACCES}));
    }

    TEST_F(I2cProgram, a_client_that_was_given_nothing_is_refused_every_op)
    {
        for (uint32_t const nobody : {0u, client(1u, 0u, 0u), client(1u, 0u, WRITE | READ)})
        {
            g = Model();
            EXPECT_EQ(run({writes(nobody), config(nobody), {nobody, transfer_request({}, {R(2u)}, {})}}), -1);
            EXPECT_EQ(statuses(), Statuses(3u, -KOS_EACCES)) << nobody;
            EXPECT_EQ(g.calls, (Calls{"open", "answer", "answer", "answer"}));
        }
    }

    TEST_F(I2cProgram, asking_for_a_rate_needs_no_right_and_answers_the_real_one)
    {
        EXPECT_EQ(run({config(client(3u, 1u, 0u)), config(A, {0x68u, 0u, 0u})}), -1);
        EXPECT_EQ(statuses(), (Statuses{0, -KOS_EINVAL}));
        EXPECT_EQ(result(0u), 99999);
        EXPECT_TRUE(data(0u).empty());
    }

    TEST_F(I2cProgram, the_bytes_of_each_segment_go_where_it_says)
    {
        Segments const mixed = {W(2u), R(3u), W(1u), R(2u, false), W(4u, true)};
        EXPECT_EQ(run({{A, transfer_request({}, mixed, {1u, 2u, 3u, 4u, 5u, 6u, 7u})}}), -1);
        EXPECT_EQ(g.written, (Bytes{1u, 2u, 3u, 4u, 5u, 6u, 7u}));
        EXPECT_EQ(statuses(), (Statuses{0}));
        EXPECT_EQ(result(0u), 12);
        EXPECT_EQ(data(0u), (Bytes{0xA0u, 0xA1u, 0xA2u, 0xA3u, 0xA4u})) << "the reads alone come back";
    }

    // The bus of the program is its own, which has no limit: a client that goes round the class meets one here.
    TEST_F(I2cProgram, a_transfer_past_the_limits_of_a_served_bus_reaches_no_device)
    {
        Segments const halves = {R(KOS_I2C_SERVED_LEN_MAX, false), R(KOS_I2C_SERVED_LEN_MAX)};
        Segments most(KOS_I2C_SEG_MAX, R(UINT16_MAX, false));
        most.back() = R(UINT16_MAX);
        Bytes never = transfer_request({}, {W(1u, true)}, {1u});
        kos_monotonic_t const no_deadline = KOS_NEVER;
        memcpy(never.data() + sizeof(struct kos_bus_req), &no_deadline, sizeof(no_deadline));
        // One segment leaves room in the message for more bytes than the class takes.
        Bytes const long_write = transfer_request({}, {W(KOS_I2C_SERVED_LEN_MAX + 1, true)},
                                                  Bytes(KOS_I2C_SERVED_LEN_MAX + 1, 5u));
        ASSERT_LE(long_write.size(), static_cast<size_t>(KOS_EP_MSG_MAX));
        EXPECT_EQ(run({{A, transfer_request({}, {R(KOS_I2C_SERVED_LEN_MAX + 1)}, {})},
                       {A, long_write},
                       {A, transfer_request({}, halves, {})},
                       {A, transfer_request({}, most, {})},
                       {A, transfer_request({}, {W(1u, true)}, {1u}, KOS_I2C_SERVED_DEADLINE_MAX_MS + 1)},
                       {A, never}}),
                  -1);
        EXPECT_EQ(statuses(), (Statuses{-KOS_EMSGSIZE, -KOS_EMSGSIZE, -KOS_EMSGSIZE, -KOS_EMSGSIZE, -KOS_EINVAL,
                                        -KOS_EINVAL}));
        EXPECT_EQ(g.calls, (Calls{"open", "answer", "answer", "answer", "answer", "answer", "answer"}));

        g = Model();
        EXPECT_EQ(run({{A, transfer_request({}, {W(1u, true)}, {1u}, KOS_I2C_SERVED_DEADLINE_MAX_MS)}}), -1);
        EXPECT_EQ(statuses(), (Statuses{0}));
        EXPECT_EQ(g.until.ns, START + KOS_I2C_SERVED_DEADLINE_MAX_MS * MS);
    }

    TEST_F(I2cProgram, the_longest_transfer_passes_whole_in_each_shape)
    {
        Bytes sent(KOS_I2C_SERVED_LEN_MAX);
        for (size_t i = 0u; i < sent.size(); i++)
        {
            sent[i] = static_cast<unsigned char>(i * 7u);
        }
        Segments eight(KOS_I2C_SEG_MAX - 1, W(1u));
        eight.push_back(W(KOS_I2C_SERVED_LEN_MAX - (KOS_I2C_SEG_MAX - 1), true));
        EXPECT_EQ(run({{A, transfer_request({}, eight, sent)}}), -1);
        EXPECT_EQ(g.written, sent);

        g = Model();
        EXPECT_EQ(run({{A, transfer_request({}, {R(KOS_I2C_SERVED_LEN_MAX)}, {})}}), -1);
        EXPECT_EQ(result(0u), KOS_I2C_SERVED_LEN_MAX);
        EXPECT_EQ(data(0u).size(), static_cast<size_t>(KOS_I2C_SERVED_LEN_MAX));
        EXPECT_EQ(data(0u).back(), static_cast<unsigned char>(0xA0u + KOS_I2C_SERVED_LEN_MAX - 1));
    }

    TEST_F(I2cProgram, a_failure_carries_the_count_and_no_byte)
    {
        g.transfer_rcs = {-KOS_EIO, -KOS_ENXIO, -KOS_EAGAIN, -KOS_ETIMEDOUT};
        g.counted = 2u;
        Bytes const both = transfer_request({}, {W(1u), R(2u)}, {9u});
        EXPECT_EQ(run({{A, both}, {A, both}, {A, both}, {A, both}, {A, both}}), -1);
        EXPECT_EQ(statuses(), (Statuses{-KOS_EIO, -KOS_ENXIO, -KOS_EAGAIN, -KOS_ETIMEDOUT, 0}));
        for (size_t i = 0u; i < 4u; i++)
        {
            EXPECT_EQ(data(i), (Bytes{2u, 0u, 0u, 0u})) << "the count alone: what an earlier read stored goes to nobody";
        }
        EXPECT_EQ(g.calls.front(), "open");
        EXPECT_EQ(std::count(g.calls.begin(), g.calls.end(), "open"), 1) << "only a held bus is opened again";
    }

    TEST_F(I2cProgram, the_deadline_of_the_request_bounds_its_transfer)
    {
        EXPECT_EQ(run({{A, transfer_request({}, {W(1u, true)}, {1u}, 7)}}), -1);
        EXPECT_EQ(g.until.ns, START + 7 * MS);
        EXPECT_EQ(statuses(), (Statuses{0}));
    }

    TEST_F(I2cProgram, a_request_whose_deadline_passed_in_the_queue_leaves_the_bus_untouched)
    {
        g.open_rcs = {-KOS_EBUSY}; // so that an open would be seen too
        Bytes const late = transfer_request({}, {W(1u, true)}, {1u}, 7);
        EXPECT_EQ(run({{A, late, START + 7 * MS}, {A, late, START + 8 * MS}}), -1);
        EXPECT_EQ(statuses(), (Statuses{-KOS_ETIMEDOUT, -KOS_ETIMEDOUT}));
        EXPECT_TRUE(data(0u).empty());
        EXPECT_EQ(g.calls, (Calls{"open", "answer", "answer"}));
    }

    TEST_F(I2cProgram, a_held_bus_is_answered_then_closed_and_opened_again)
    {
        g.transfer_rcs = {-KOS_EBUSY};
        EXPECT_EQ(run({writes(A), writes(B, {0x1Eu})}), -1);
        EXPECT_EQ(statuses(), (Statuses{-KOS_EBUSY, 0}));
        EXPECT_EQ(g.calls, (Calls{"open", "0x68/0 at 99999", "answer", "close", "open", "0x1e/0 at 99999", "answer"}))
            << "the client has its answer before the recovery";
    }

    TEST_F(I2cProgram, a_bus_still_held_is_tried_once_by_each_request)
    {
        g.transfer_rcs = {-KOS_EBUSY};
        g.open_rcs = {0, -KOS_EBUSY, -KOS_EBUSY, -KOS_EBUSY, 0};
        EXPECT_EQ(run({writes(A), writes(A), config(A), writes(A), writes(A)}), -1);
        EXPECT_EQ(statuses(), (Statuses{-KOS_EBUSY, -KOS_EBUSY, -KOS_EBUSY, 0, 0}));
        EXPECT_EQ(g.calls, (Calls{"open", "0x68/0 at 99999", "answer", "close", "open", "open", "answer", "open",
                                  "answer", "open", "0x68/0 at 99999", "answer", "0x68/0 at 99999", "answer"}));
    }

    TEST_F(I2cProgram, a_bus_held_as_it_starts_is_no_reason_to_end)
    {
        g.open_rcs = {-KOS_EBUSY};
        EXPECT_EQ(run({writes(A)}), -1);
        EXPECT_EQ(statuses(), (Statuses{0}));
    }

    TEST_F(I2cProgram, a_malformed_request_reaches_no_device)
    {
        Bytes const good = transfer_request({}, {W(2u, true)}, {1u, 2u});
        std::deque<Arrival> script;
        auto const with = [&](size_t offset, unsigned char value)
        {
            Bytes bad = good;
            bad[offset] = value;
            script.push_back({A, bad});
        };
        with(offsetof(struct kos_bus_req, proto), KOS_BUS_SPI);
        with(offsetof(struct kos_bus_req, op), KOS_BUS_OP_BEGIN);
        with(offsetof(struct kos_bus_req, op), 9u);
        with(offsetof(struct kos_bus_req, device), 1u);
        with(offsetof(struct kos_bus_req, word_bits), 8u);
        with(offsetof(struct kos_bus_req, nseg), 0u);
        with(offsetof(struct kos_bus_req, nseg), KOS_BUS_SEG_MAX + 1);
        // As many as a message holds, the framing whole.
        script.push_back({A, transfer_request({}, Segments((KOS_EP_MSG_MAX - 20u) / 8u, W(0u, true)), {})});
        script.push_back({A, transfer_request({}, {W(2u)}, {1u, 2u})});       // no STOP
        script.push_back({A, transfer_request({}, {R(0u)}, {})});             // an empty read
        script.push_back({A, transfer_request({}, {W(3u, true)}, {1u, 2u})}); // a byte of the message before
        script.push_back({A, transfer_request({}, {W(1u, true)}, {1u, 2u})});
        script.push_back({A, Bytes(good.begin(), good.begin() + sizeof(struct kos_bus_req) - 1)});
        script.push_back({A, Bytes(good.begin(), good.begin() + sizeof(struct kos_bus_req) + 4)});
        script.push_back({A, {}});
        Arrival ask = config(A);
        ask.request.push_back(0u);
        script.push_back(ask);
        ask = config(A);
        ask.request[offsetof(struct kos_bus_req, nseg)] = 1u;
        script.push_back(ask);
        size_t const count = script.size();
        EXPECT_EQ(run(script), -1);
        EXPECT_EQ(statuses(), Statuses(count, -KOS_EINVAL));
        EXPECT_EQ(g.calls.size(), 1u + count) << "the open and the answers";
    }

    TEST_F(I2cProgram, a_plain_send_is_no_request)
    {
        Arrival send = writes(A);
        send.plain = true;
        EXPECT_EQ(run({send, writes(A)}), -1);
        EXPECT_EQ(g.replies.size(), 1u);
    }

    TEST_F(I2cProgram, what_it_cannot_start_with_is_its_exit_status)
    {
        EXPECT_EQ(run_program({"/dev/i2c1"}), KOS_EINVAL);
        g = Model();
        g.open_rcs = {-KOS_EACCES};
        EXPECT_EQ(run({}), KOS_EACCES);
    }

    TEST_F(I2cProgram, a_refused_receive_ends_it)
    {
        for (int const error : {KOS_EBADF, KOS_EFAULT})
        {
            g = Model();
            g.refused_receive = 1u;
            g.refusal = -error;
            EXPECT_EQ(run({}), error);
        }
    }
}
