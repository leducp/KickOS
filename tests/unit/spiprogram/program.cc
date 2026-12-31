// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The spi program against a scripted kernel: whose chip select a request may name, whose setting it is
// clocked with, who has the bus while a client holds it, and what ends the program. A receive past the
// script's end ends the run.

#include <kickos/driver/spi.h>
#include <kickos/driver/spi_calls.h>
#include <kickos/sys.h>
#include <kickos/sys/bus.h>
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

int spi_main(int argc, char** argv);

namespace
{
    constexpr kos_cap_t SERVED = 0x41;
    constexpr kos_cap_t HOLD = 0x42;
    constexpr int64_t MS = 1000000;
    constexpr int64_t START = 0x300000000; // past 32 bits, as the deadline of a BEGIN crosses in two words
    constexpr int32_t BYTES = sizeof(struct kos_bus_rsp);

    constexpr uint32_t client(uint32_t number, uint32_t selects)
    {
        return selects | (number << KOS_BADGE_SELECT_BITS) | KOS_RIGHT_TRANSFER;
    }

    // Two clients of chip select 0, the second of 1 and of none too.
    constexpr uint32_t A = client(1u, 1u << 0);
    constexpr uint32_t B = client(2u, (1u << 0) | (1u << 1) | (1u << KOS_SPI_CS_NONE));

    constexpr char const* SELECTS[] = {"flash", "sensor"};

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
        std::vector<unsigned char> request;
        int64_t at = 0; // when it comes, 0 for at once
        bool plain = false; // a send, which wants no reply
    };
    using Queue = std::deque<Arrival>;

    struct Pass
    {
        kos_cap_t ep;
        int64_t until;
    };

    struct Model
    {
        // By endpoint, as the kernel queues them.
        Queue every;
        Queue hold;
        std::vector<Pass> passes;
        std::vector<std::vector<unsigned char>> replies;
        Calls calls; // of the engine
        int64_t now = START;
        int64_t transfer_ns = 0; // how long a transfer takes
        int32_t transfer_rc = 0;
        int32_t begin_rc = 0;
        int32_t open_rc = 0;
        int64_t clock_until = 0; // of the last transfer
        // The pass, from 1, that answers `refusal`, 0 for none.
        size_t refused_pass = 0u;
        int32_t refusal = 0;
        int status = -1; // of its exit
    };
    Model g;
    // More than any script needs. A loop that never ends would fill the memory of the machine.
    constexpr size_t PASSES_MAX = 32u;

    std::string named(char const* call, struct kos_spi_device const* d)
    {
        return std::string(call) + " cs" + std::to_string(d->cs) + " at " + std::to_string(d->hz);
    }

    int32_t device_open(struct kos_spi_device* d, struct kos_spi_bus* b, struct kos_spi_device_config const* cfg)
    {
        if (cfg->hz == 0u)
        {
            return -KOS_EINVAL;
        }
        d->bus = b;
        d->hz = cfg->hz;
        d->cs = cfg->cs;
        d->mode = cfg->mode;
        d->word_bits = cfg->word_bits;
        return static_cast<int32_t>(cfg->hz);
    }

    // The board names two chip selects.
    int32_t cs_find(struct kos_spi_bus const*, char const* name, uint8_t* cs)
    {
        for (uint8_t i = 0u; i < 2u; i++)
        {
            if (strcmp(name, SELECTS[i]) == 0)
            {
                *cs = i;
                return 0;
            }
        }
        return -KOS_ENOENT;
    }

    // The bytes that come back tell the word size and hold what was sent. It stops at the deadline.
    int32_t transfer(struct kos_spi_device* d, unsigned char const* tx, unsigned char* rx, uint32_t len,
                     kos_monotonic_t until)
    {
        g.calls.push_back(named("transfer", d));
        g.clock_until = until.ns;
        if (until.ns < g.now + g.transfer_ns)
        {
            g.now = until.ns;
            return -KOS_ETIMEDOUT;
        }
        g.now += g.transfer_ns;
        if (g.transfer_rc < 0)
        {
            return g.transfer_rc;
        }
        for (uint32_t i = 0u; i < len; i++)
        {
            rx[i] = static_cast<unsigned char>(tx[i] + d->word_bits);
        }
        return 0;
    }

    int32_t begin(struct kos_spi_device* d, kos_monotonic_t)
    {
        if (g.begin_rc == 0)
        {
            g.calls.push_back(named("begin", d));
        }
        return g.begin_rc;
    }

    int32_t end(struct kos_spi_device* d, kos_monotonic_t)
    {
        g.calls.push_back(named("end", d));
        return 0;
    }

    int32_t bus_close(struct kos_spi_bus*)
    {
        return 0;
    }

    constexpr struct kos_spi_calls ENGINE = {
        .served = false,
        .device_open = device_open,
        .cs_find = cs_find,
        .transfer = transfer,
        .begin = begin,
        .end = end,
        .bus_close = bus_close,
    };
}

extern "C"
{
    [[noreturn]] void __wrap_exit(int status)
    {
        throw Exited{status};
    }

    int kos_find_served(char const* name, kos_cap_t* out)
    {
        EXPECT_STREQ(name, "/svc/flash");
        *out = SERVED;
        return 0;
    }

    int kos_find_hold(char const* name, kos_cap_t* out)
    {
        EXPECT_STREQ(name, "/svc/flash");
        *out = HOLD;
        return 0;
    }

    int32_t kos_spi_bus_open(struct kos_spi_bus* b, char const* name, struct kos_spi_bus_config const* cfg)
    {
        EXPECT_STREQ(name, "/dev/spi1");
        EXPECT_EQ(cfg, nullptr) << "the open finds the event of the bus itself";
        *b = {};
        if (g.open_rc == 0)
        {
            b->calls = &ENGINE;
        }
        return g.open_rc;
    }

    int64_t kickos_monotonic_now(void)
    {
        return g.now;
    }

    // Takes a message before it looks at the deadline, as the kernel does.
    int32_t kos_reply_recv(kos_reply_t reply_to, void* buf, uintptr_t lens, struct kos_reply_recv_opts* opts)
    {
        g.passes.push_back({opts->ep, opts->until.ns});
        if (g.passes.size() > PASSES_MAX)
        {
            fprintf(stderr, "the program's loop never ends: %zu receives\n", g.passes.size());
            fflush(stderr);
            _Exit(1);
        }
        if (g.passes.size() == g.refused_pass)
        {
            return g.refusal;
        }
        if (reply_to != KOS_REPLY_NONE)
        {
            unsigned char const* const p = static_cast<unsigned char const*>(buf);
            g.replies.emplace_back(p, p + kos_call_lens_send(lens));
        }
        Queue* queue = &g.every;
        if (opts->ep == HOLD)
        {
            queue = &g.hold;
        }
        if (queue->empty() or queue->front().at > opts->until.ns)
        {
            if (opts->until.ns == kos_monotonic_t(KOS_NEVER).ns)
            {
                throw Done{};
            }
            g.now = opts->until.ns;
            return -KOS_ETIMEDOUT;
        }
        Arrival const got = queue->front();
        queue->pop_front();
        g.now = std::max(g.now, got.at);
        memcpy(buf, got.request.data(), got.request.size());
        opts->info.badge = got.badge;
        opts->info.reply_to = 77u;
        if (got.plain)
        {
            opts->info.reply_to = KOS_REPLY_NONE;
        }
        return static_cast<int32_t>(got.request.size());
    }
}

namespace
{
    kos_monotonic_t in_ms(int64_t ms)
    {
        return kos_monotonic_t{START + ms * MS};
    }

    struct Setting
    {
        uint8_t cs = 0u;
        uint32_t hz = 1000000u;
        uint8_t mode = 0u;
        uint8_t word_bits = 8u;
    };

    // `until` is a BEGIN's and a transfer's, and `len` a transfer's, whose bytes are zero.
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
        if (op == KOS_BUS_OP_BEGIN or op == KOS_BUS_OP_XFER)
        {
            struct kos_bus_deadline const deadline = {
                static_cast<uint32_t>(until.ns), static_cast<uint32_t>(static_cast<uint64_t>(until.ns) >> 32)};
            out.resize(sizeof(req) + sizeof(deadline) + len);
            memcpy(out.data() + sizeof(req), &deadline, sizeof(deadline));
        }
        memcpy(out.data(), &req, sizeof(req));
        return out;
    }

    Arrival xfer(uint32_t badge, Setting const& s = {}, size_t len = 2u, int64_t ms = 900)
    {
        return {badge, request(KOS_BUS_OP_XFER, s, in_ms(ms), len)};
    }

    // The name goes with its final zero.
    Arrival finds(uint32_t badge, char const* name)
    {
        std::vector<unsigned char> out = request(KOS_BUS_OP_CS_FIND, {KOS_SPI_CS_NONE});
        out.insert(out.end(), name, name + strlen(name) + 1u);
        return {badge, out};
    }

    Arrival takes(uint32_t badge, Setting const& s = {}, int64_t ms = 500)
    {
        return {badge, request(KOS_BUS_OP_BEGIN, s, in_ms(ms))};
    }

    Arrival ends(uint32_t badge, Setting const& s = {})
    {
        return {badge, request(KOS_BUS_OP_END, s)};
    }

    Arrival config(uint32_t badge, Setting const& s = {})
    {
        return {badge, request(KOS_BUS_OP_CONFIG, s)};
    }

    // Its exit status, or -1 where the script ended the run.
    int run_program(std::vector<char const*> args)
    {
        args.insert(args.begin(), "flash");
        std::vector<char*> argv;
        for (char const* a : args)
        {
            argv.push_back(const_cast<char*>(a));
        }
        argv.push_back(nullptr);
        try
        {
            (void)spi_main(static_cast<int>(args.size()), argv.data());
        }
        catch (Done const&)
        {
        }
        catch (Exited const& e)
        {
            g.status = e.status;
        }
        return g.status;
    }

    // Each reply's status, or the count of the bytes that follow it.
    Statuses run(Queue every, Queue hold = {})
    {
        g.every = std::move(every);
        g.hold = std::move(hold);
        EXPECT_EQ(run_program({"/dev/spi1", "/svc/flash"}), -1) << "the program ended";
        Statuses out;
        for (std::vector<unsigned char> const& reply : g.replies)
        {
            struct kos_bus_rsp rsp;
            EXPECT_GE(reply.size(), sizeof(rsp));
            memcpy(&rsp, reply.data(), sizeof(rsp));
            EXPECT_EQ(reply.size(), sizeof(rsp) + rsp.len);
            EXPECT_LE(rsp.status, 0);
            if (rsp.status < 0)
            {
                EXPECT_EQ(rsp.len, 0u);
                out.push_back(rsp.status);
            }
            else
            {
                out.push_back(rsp.len);
            }
        }
        return out;
    }

    struct SpiProgram : ::testing::Test
    {
        void SetUp() override
        {
            g = {};
        }
    };

    TEST_F(SpiProgram, it_serves_once_its_bus_is_open)
    {
        EXPECT_EQ(run({}), Statuses{});
        ASSERT_EQ(g.passes.size(), 1u);
        EXPECT_EQ(g.passes[0].ep, SERVED);
    }

    TEST_F(SpiProgram, it_ends_with_the_errno_of_what_it_cannot_start_with)
    {
        EXPECT_EQ(run_program({"/dev/spi1"}), KOS_EINVAL);
        g = {};
        EXPECT_EQ(run_program({"/dev/spi1", "/svc/flash", "9"}), KOS_EINVAL);
        g = {};
        g.open_rc = -KOS_EACCES;
        EXPECT_EQ(run_program({"/dev/spi1", "/svc/flash"}), KOS_EACCES);
        EXPECT_TRUE(g.passes.empty());
    }

    TEST_F(SpiProgram, a_client_s_bad_buffer_does_not_end_it_and_a_refused_receive_does)
    {
        g.refused_pass = 2u;
        g.refusal = -KOS_EFAULT;
        EXPECT_EQ(run({xfer(A), xfer(B)}), (Statuses{2})) << "the second client is served";
        EXPECT_EQ(g.calls.size(), 2u);
        g = {};
        g.refused_pass = 1u;
        g.refusal = -KOS_EBADF;
        EXPECT_EQ(run_program({"/dev/spi1", "/svc/flash"}), KOS_EBADF);
    }

    TEST_F(SpiProgram, a_plain_send_is_dropped_with_no_answer)
    {
        Arrival sent = xfer(A);
        sent.plain = true;
        EXPECT_EQ(run({sent, xfer(B)}), (Statuses{2}));
        EXPECT_EQ(g.calls.size(), 1u);
    }

    TEST_F(SpiProgram, two_clients_of_one_chip_select_are_each_clocked_with_their_own_setting)
    {
        Setting const first = {0u, 1000000u, 0u, 8u};
        EXPECT_EQ(run({xfer(A, first), xfer(B, {0u, 400000u, 3u, 7u}), xfer(A, first)}),
                  (Statuses{2, 2, 2}));
        ASSERT_EQ(g.replies.size(), 3u);
        EXPECT_EQ(g.replies[0][BYTES], 8u);
        EXPECT_EQ(g.replies[1][BYTES], 7u);
        EXPECT_EQ(g.replies[2][BYTES], 8u);
        EXPECT_EQ(g.calls, (Calls{"transfer cs0 at 1000000", "transfer cs0 at 400000", "transfer cs0 at 1000000"}));
    }

    TEST_F(SpiProgram, the_bytes_come_back_in_their_order)
    {
        std::vector<unsigned char> sent = request(KOS_BUS_OP_XFER, {}, in_ms(900));
        for (unsigned char const b : {10, 20, 30, 40, 50})
        {
            sent.push_back(b);
        }
        EXPECT_EQ(run({{A, sent}}), (Statuses{5}));
        ASSERT_EQ(g.replies.size(), 1u);
        EXPECT_EQ(std::vector<unsigned char>(g.replies[0].begin() + BYTES, g.replies[0].end()),
                  (std::vector<unsigned char>{18u, 28u, 38u, 48u, 58u}));
    }

    // The bus of the program is its own, which has no limit: a client that goes round the class meets it here.
    TEST_F(SpiProgram, the_deadline_of_a_transfer_is_mandatory_bounded_and_the_engine_s)
    {
        EXPECT_EQ(run({xfer(A, {}, 2u, KOS_SPI_SERVED_DEADLINE_MAX_MS + 1),
                       {A, request(KOS_BUS_OP_XFER, {}, KOS_NEVER, 2u)}, xfer(A, {}, 2u, 0)}),
                  (Statuses{-KOS_EINVAL, -KOS_EINVAL, -KOS_ETIMEDOUT}));
        EXPECT_TRUE(g.calls.empty());
        g = {};
        EXPECT_EQ(run({xfer(A, {}, 2u, KOS_SPI_SERVED_DEADLINE_MAX_MS)}), (Statuses{2}));
        EXPECT_EQ(g.clock_until, in_ms(KOS_SPI_SERVED_DEADLINE_MAX_MS).ns);
        g = {};
        g.transfer_ns = 2000 * MS;
        EXPECT_EQ(run({xfer(A, {}, 2u, 30), config(B)}), (Statuses{-KOS_ETIMEDOUT, 4}));
        EXPECT_EQ(g.now, in_ms(30).ns) << "the next client waits no longer than that";
    }

    TEST_F(SpiProgram, a_chip_select_is_found_by_name_where_the_badge_has_it)
    {
        EXPECT_EQ(run({finds(B, "sensor"), finds(A, "flash"), finds(A, "sensor"), finds(A, "lost")}),
                  (Statuses{1, 1, -KOS_EACCES, -KOS_ENOENT}));
        EXPECT_EQ(g.replies[0][BYTES], 1u);
        EXPECT_EQ(g.replies[1][BYTES], 0u);
        EXPECT_TRUE(g.calls.empty());
        g = {};
        Arrival open_ended = finds(A, "flash");
        open_ended.request.back() = 'x';
        Arrival nameless = finds(A, "flash");
        nameless.request.resize(sizeof(struct kos_bus_req));
        EXPECT_EQ(run({open_ended, nameless, finds(A & ~uint32_t{KOS_RIGHT_TRANSFER}, "flash")}),
                  (Statuses{-KOS_EINVAL, -KOS_EINVAL, -KOS_EACCES}));
    }

    TEST_F(SpiProgram, a_config_answers_the_rate_and_touches_nothing)
    {
        EXPECT_EQ(run({config(A), config(A, {0u, 0u})}), (Statuses{4, -KOS_EINVAL})) << "the engine's refusal";
        uint32_t hz = 0u;
        memcpy(&hz, g.replies[0].data() + BYTES, sizeof(hz));
        EXPECT_EQ(hz, 1000000u);
        EXPECT_TRUE(g.calls.empty());
    }

    TEST_F(SpiProgram, a_chip_select_outside_the_badge_is_refused_for_every_op)
    {
        for (uint8_t const cs : {uint8_t{1u}, uint8_t{KOS_SPI_CS_NONE}, uint8_t{16u}, uint8_t{31u}, uint8_t{255u}})
        {
            g = {};
            Setting const s = {cs};
            EXPECT_EQ(run({xfer(A, s), config(A, s), takes(A, s), ends(A, s)}),
                      (Statuses{-KOS_EACCES, -KOS_EACCES, -KOS_EACCES, -KOS_EACCES}))
                << int{cs};
            EXPECT_TRUE(g.calls.empty()) << "a refused chip select reached the bus";
        }
        g = {};
        EXPECT_EQ(run({xfer(B, {1u}), xfer(B, {KOS_SPI_CS_NONE})}), (Statuses{2, 2})) << "the control";
    }

    TEST_F(SpiProgram, a_client_without_the_right_or_a_badge_does_nothing)
    {
        for (uint32_t const badge : {A & ~uint32_t{KOS_RIGHT_TRANSFER}, uint32_t{KOS_BADGE_NONE}})
        {
            g = {};
            EXPECT_EQ(run({xfer(badge), takes(badge), config(badge)}),
                      (Statuses{-KOS_EACCES, -KOS_EACCES, -KOS_EACCES}));
            EXPECT_TRUE(g.calls.empty());
        }
    }

    TEST_F(SpiProgram, a_malformed_transfer_is_refused_before_the_bus)
    {
        Arrival cut = xfer(A, {}, 0u);
        cut.request.pop_back();
        Arrival no_header = cut;
        no_header.request.resize(sizeof(struct kos_bus_req) - 1u);
        Arrival segments = xfer(A);
        segments.request[offsetof(struct kos_bus_req, nseg)] = 1u;
        EXPECT_EQ(run({cut, no_header, segments, xfer(A, {}, 0u)}),
                  (Statuses{-KOS_EINVAL, -KOS_EINVAL, -KOS_EINVAL, -KOS_EINVAL}));
        EXPECT_TRUE(g.calls.empty());
        g = {};
        EXPECT_EQ(run({xfer(A, {}, KOS_SPI_SERVED_LEN_MAX)}), (Statuses{KOS_SPI_SERVED_LEN_MAX}));
    }

    TEST_F(SpiProgram, a_begin_that_arrives_past_its_deadline_holds_nothing)
    {
        Arrival late = takes(A, {}, 10);
        late.at = in_ms(10).ns;
        EXPECT_EQ(run({late, xfer(B)}), (Statuses{-KOS_ETIMEDOUT, 2})) << "the bus is the next client's";
        EXPECT_EQ(g.calls, (Calls{"transfer cs0 at 1000000"}));
    }

    // Served, it would take the rest from what the buffer still held of an earlier one.
    TEST_F(SpiProgram, a_begin_with_no_whole_deadline_is_refused)
    {
        Arrival cut = takes(A);
        cut.request.pop_back();
        EXPECT_EQ(run({takes(A), cut, xfer(B)}, {ends(A)}), (Statuses{0, 0, -KOS_EINVAL, 2}));
    }

    TEST_F(SpiProgram, the_holder_s_transfers_run_on_the_device_of_its_begin)
    {
        Setting const s = {1u, 400000u};
        EXPECT_EQ(run({takes(B, s)}, {xfer(B, s), ends(B, s)}), (Statuses{0, 2, 0}));
        EXPECT_EQ(g.calls, (Calls{"begin cs1 at 400000", "transfer cs1 at 400000", "end cs1 at 400000"}));
    }

    // Only a client that keeps to no rule of the class sends these.
    TEST_F(SpiProgram, a_client_that_does_not_hold_the_bus_is_eperm_and_the_holder_goes_on)
    {
        // The last one's chip select and rights are the holder's.
        EXPECT_EQ(run({takes(A)}, {xfer(B), ends(B), takes(B), xfer(client(3u, 1u << 0)), xfer(A), ends(A)}),
                  (Statuses{0, -KOS_EPERM, -KOS_EPERM, -KOS_EPERM, -KOS_EPERM, 2, 0}));
        EXPECT_EQ(g.calls, (Calls{"begin cs0 at 1000000", "transfer cs0 at 1000000", "end cs0 at 1000000"}));
    }

    TEST_F(SpiProgram, a_malformed_request_of_the_holder_ends_its_transaction)
    {
        for (Arrival const& bad : {config(B), Arrival{B, {0u}}, xfer(B, {2u})})
        {
            g = {};
            Statuses const got = run({takes(B), xfer(A)}, {bad});
            ASSERT_EQ(got.size(), 3u);
            EXPECT_LT(got[1], 0);
            EXPECT_EQ(got[2], 2) << "the bus is the next client's";
            EXPECT_EQ(g.now, START) << "before the deadline";
        }
    }

    // The class refuses another device before it sends, so only a client that goes round it does this.
    TEST_F(SpiProgram, the_holder_is_clocked_on_the_device_of_its_begin_whatever_it_names)
    {
        EXPECT_EQ(run({takes(B, {0u, 1000000u})}, {xfer(B, {1u, 400000u, 3u, 7u}), ends(B)}), (Statuses{0, 2, 0}));
        EXPECT_EQ(g.calls[1], "transfer cs0 at 1000000");
        EXPECT_EQ(g.replies[1][BYTES], 8u);
    }

    TEST_F(SpiProgram, a_failed_transfer_of_the_holder_frees_the_bus)
    {
        g.transfer_rc = -KOS_EIO;
        EXPECT_EQ(run({takes(A), config(B)}, {xfer(A)}), (Statuses{0, -KOS_EIO, 4}));
        EXPECT_EQ(g.now, START) << "before the deadline";
    }

    TEST_F(SpiProgram, a_refused_begin_and_an_end_of_nothing_hold_nothing)
    {
        g.begin_rc = -KOS_EIO;
        EXPECT_EQ(run({takes(A), takes(A, {}, KOS_SPI_SERVED_DEADLINE_MAX_MS + 1), ends(A)}),
                  (Statuses{-KOS_EIO, -KOS_EINVAL, -KOS_EPERM}));
        EXPECT_TRUE(g.calls.empty());
        for (Pass const& pass : g.passes)
        {
            EXPECT_EQ(pass.ep, SERVED);
        }
    }

    TEST_F(SpiProgram, the_loop_takes_the_holder_alone_until_its_end)
    {
        EXPECT_EQ(run({takes(A), xfer(B, {1u}, 1u)}, {xfer(B, {}, 1u), xfer(A, {}, 1u), ends(A)}),
                  (Statuses{0, -KOS_EPERM, 1, 0, 1}));
        EXPECT_EQ(g.calls, (Calls{"begin cs0 at 1000000", "transfer cs0 at 1000000", "end cs0 at 1000000",
                                  "transfer cs1 at 1000000"}));
        kos_cap_t const eps[] = {SERVED, HOLD, HOLD, HOLD, SERVED, SERVED};
        ASSERT_EQ(g.passes.size(), 6u);
        for (size_t i = 0; i < g.passes.size(); i++)
        {
            EXPECT_EQ(g.passes[i].ep, eps[i]) << i;
            int64_t want = kos_monotonic_t(KOS_NEVER).ns;
            if (eps[i] == HOLD)
            {
                want = in_ms(500).ns;
            }
            EXPECT_EQ(g.passes[i].until, want) << i;
        }
    }

    TEST_F(SpiProgram, a_silent_holder_loses_the_bus_at_its_deadline)
    {
        EXPECT_EQ(run({takes(A), xfer(B, {1u}, 1u)}), (Statuses{0, 1}));
        EXPECT_EQ(g.calls, (Calls{"begin cs0 at 1000000", "end cs0 at 1000000", "transfer cs1 at 1000000"}));
        EXPECT_EQ(g.now, in_ms(500).ns);
    }

    TEST_F(SpiProgram, a_transfer_running_at_the_deadline_stops_and_the_bus_is_free)
    {
        int64_t const until = in_ms(500).ns;
        g.transfer_ns = 20 * MS;
        Arrival late = xfer(A, {}, 1u);
        late.at = until - 1;
        EXPECT_EQ(run({takes(A), xfer(B, {1u}, 1u)}, {late, xfer(A, {}, 1u)}), (Statuses{0, -KOS_ETIMEDOUT, 1}));
        EXPECT_EQ(g.calls, (Calls{"begin cs0 at 1000000", "transfer cs0 at 1000000", "transfer cs1 at 1000000"}));
        EXPECT_EQ(g.now, until + g.transfer_ns) << "the other client's starts at the deadline";
        EXPECT_EQ(g.hold.size(), 1u) << "and no second one of the holder";
    }

    TEST_F(SpiProgram, a_transfer_of_the_holder_that_runs_into_its_own_deadline_frees_the_bus)
    {
        g.transfer_ns = 20 * MS;
        EXPECT_EQ(run({takes(A), config(B)}, {xfer(A, {}, 1u, 10)}), (Statuses{0, -KOS_ETIMEDOUT, 4}));
        EXPECT_EQ(g.now, in_ms(10).ns) << "well before the deadline of the transaction";
    }

    // The client never learns that it holds the bus, and nobody waits for it past the deadline it asked for.
    TEST_F(SpiProgram, a_begin_whose_reply_is_refused_holds_the_bus_to_its_deadline)
    {
        g.refused_pass = 2u;
        g.refusal = -KOS_EFAULT;
        EXPECT_EQ(run({takes(A), xfer(B, {1u}, 1u)}), (Statuses{1}));
        EXPECT_EQ(g.calls, (Calls{"begin cs0 at 1000000", "end cs0 at 1000000", "transfer cs1 at 1000000"}));
        EXPECT_EQ(g.now, in_ms(500).ns);
    }

    // The receive takes a message that is there before it looks at its deadline.
    TEST_F(SpiProgram, requests_queued_on_the_hold_endpoint_do_not_put_the_deadline_off)
    {
        Arrival late = xfer(B, {}, 1u);
        late.at = in_ms(500).ns;
        EXPECT_EQ(run({takes(A)}, {late, xfer(B, {}, 1u), xfer(B, {}, 1u)}), (Statuses{0, -KOS_EPERM}));
        EXPECT_EQ(g.calls, (Calls{"begin cs0 at 1000000", "end cs0 at 1000000"}));
        EXPECT_EQ(g.hold.size(), 2u) << "the loop is back on the first endpoint";
    }
}
