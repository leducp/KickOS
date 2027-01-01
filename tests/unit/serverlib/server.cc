// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The library of a program that serves a path: whom each turn answers and with what, what ends the program,
// and what a client makes of an answer.

#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/request.h>
#include <kickos/sys/server.h>

#include <gtest/gtest.h>

#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <vector>

namespace
{
    constexpr kos_cap_t SERVED = 0x41;
    constexpr kos_reply_t CALLER = 0x700000003;
    constexpr int64_t NOW = 0x500000007;
    constexpr int64_t MS = 1000000;

    constexpr int THREAD_ENDED = -2;

    using Bytes = std::vector<unsigned char>;

    struct Exited
    {
        int status;
    };

    struct Model
    {
        // What the next receive brings.
        int rc = 0;
        kos_reply_t from = KOS_REPLY_NONE;
        // What the last one was given.
        kos_reply_t answered = 77u;
        Bytes answer;
        size_t size = 0u;
        struct kos_recv asked = {};
        // What kos_call answers: its return, and the bytes of the reply.
        int32_t call_rc = 0;
        Bytes reply;
    };
    Model g;

    Bytes answer_of(int32_t result, Bytes const& data = {})
    {
        Bytes out(sizeof(result));
        memcpy(out.data(), &result, sizeof(result));
        out.insert(out.end(), data.begin(), data.end());
        return out;
    }

    class Service : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            g = Model();
            kos_server_open(&s, "/svc/thing");
        }

        // The exit status of a turn that ends the program, THREAD_ENDED for its thread alone, or -1.
        int turn()
        {
            try
            {
                kos_server_next(&s, msg, sizeof(msg));
            }
            catch (Exited const& e)
            {
                return e.status;
            }
            return -1;
        }

        struct kos_server s;
        unsigned char msg[8] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
    };
}

extern "C"
{
    int64_t kickos_monotonic_now(void)
    {
        return NOW;
    }

    int kos_find_served(char const* path, kos_cap_t* out)
    {
        if (strcmp(path, "/svc/thing") != 0)
        {
            return -KOS_EACCES;
        }
        *out = SERVED;
        return 0;
    }

    int kos_reply_recv(kos_reply_t reply_to, void* buf, size_t reply_len, size_t recv_cap, struct kos_recv* r)
    {
        unsigned char const* const p = static_cast<unsigned char const*>(buf);
        g.answered = reply_to;
        g.answer.assign(p, p + reply_len);
        g.size = recv_cap;
        g.asked = *r;
        r->reply_to = g.from;
        return g.rc;
    }

    int32_t kos_call(kos_cap_t, void* buf, size_t, size_t cap, kos_monotonic_t)
    {
        if (g.call_rc < 0)
        {
            return g.call_rc;
        }
        EXPECT_LE(g.reply.size(), cap);
        std::copy(g.reply.begin(), g.reply.end(), static_cast<unsigned char*>(buf));
        return static_cast<int32_t>(g.reply.size());
    }

    [[noreturn]] void kos_thread_exit(int)
    {
        throw Exited{THREAD_ENDED};
    }

    [[noreturn]] void __wrap_exit(int status)
    {
        throw Exited{status};
    }
}

namespace
{
    TEST_F(Service, each_turn_answers_the_last_client_once_then_receives)
    {
        g.from = CALLER;
        EXPECT_EQ(turn(), -1);
        EXPECT_EQ(g.answered, KOS_REPLY_NONE) << "nobody has called yet";
        EXPECT_EQ(g.size, sizeof(msg));
        EXPECT_EQ(g.asked.ep, SERVED);
        EXPECT_EQ(g.asked.until.ns, KOS_NEVER.ns);
        EXPECT_EQ(g.asked.event.bits, 0u);
        EXPECT_EQ(s.client, CALLER);
        EXPECT_EQ(s.answer, 0u) << "an answer the program forgets is empty, never the last one";

        s.answer = 3u;
        g.from = KOS_REPLY_NONE;
        EXPECT_EQ(turn(), -1);
        EXPECT_EQ(g.answered, CALLER);
        EXPECT_EQ(g.answer, (Bytes{1u, 2u, 3u}));
        EXPECT_EQ(s.client, KOS_REPLY_NONE) << "a plain send has no client";

        EXPECT_EQ(turn(), -1);
        EXPECT_EQ(g.answered, KOS_REPLY_NONE);
    }

    TEST_F(Service, a_client_taken_out_is_left_for_later)
    {
        g.from = CALLER;
        EXPECT_EQ(turn(), -1);
        s.client = KOS_REPLY_NONE;
        EXPECT_EQ(turn(), -1);
        EXPECT_EQ(g.answered, KOS_REPLY_NONE);
    }

    TEST_F(Service, the_program_sets_the_deadline_the_event_and_the_endpoint_of_each_turn)
    {
        s.in.until = {NOW + MS};
        s.in.event = {5u, 2u};
        s.in.ep = 0x42u;
        EXPECT_EQ(turn(), -1);
        EXPECT_EQ(turn(), -1);
        EXPECT_EQ(g.asked.until.ns, NOW + MS);
        EXPECT_EQ(g.asked.event.bits, 2u);
        EXPECT_EQ(g.asked.ep, 0x42u) << "and they stay";
    }

    TEST_F(Service, only_a_deadline_returns_with_nothing_and_any_other_refusal_ends_the_program)
    {
        for (int const rc : {-KOS_ETIMEDOUT, -KOS_EAGAIN})
        {
            g.rc = rc;
            EXPECT_EQ(turn(), -1);
            EXPECT_EQ(s.client, KOS_REPLY_NONE);
        }
        for (int const error : {KOS_EBADF, KOS_EFAULT})
        {
            g.rc = -error;
            EXPECT_EQ(turn(), error);
        }
    }

    TEST_F(Service, a_cancelled_thread_ends_alone)
    {
        g.rc = -KOS_ECANCELED;
        EXPECT_EQ(turn(), THREAD_ENDED);
    }

    TEST_F(Service, a_path_the_task_does_not_serve_ends_the_program)
    {
        int status = -1;
        try
        {
            kos_server_open(&s, "/svc/other");
        }
        catch (Exited const& e)
        {
            status = e.status;
        }
        EXPECT_EQ(status, KOS_EACCES);
    }

    TEST_F(Service, the_deadline_of_a_request_is_one_to_come_and_not_too_far)
    {
        unsigned char at[sizeof(kos_monotonic_t) + 1u];
        auto const read = [&](int64_t ns, kos_monotonic_t* until)
        {
            memcpy(at + 1, &ns, sizeof(ns)); // at an odd address, as behind a header of any length
            return kos_request_deadline(at + 1, 10u, until);
        };
        kos_monotonic_t until = {};
        EXPECT_EQ(read(NOW + 10 * MS, &until), 0);
        EXPECT_EQ(until.ns, NOW + 10 * MS);
        EXPECT_EQ(read(NOW + 1, &until), 0);
        EXPECT_EQ(read(NOW + 10 * MS + 1, &until), -KOS_EINVAL);
        EXPECT_EQ(read(INT64_MAX, &until), -KOS_EINVAL);
        for (int64_t const past : {NOW, int64_t{0}, int64_t{-1}, INT64_MIN})
        {
            EXPECT_EQ(read(past, &until), -KOS_ETIMEDOUT) << past;
        }
    }

    TEST_F(Service, a_client_gets_the_result_and_the_length_of_the_data)
    {
        size_t data = 9u;
        auto const call = [&]() { return kos_request_call(2u, msg, 0u, sizeof(msg), KOS_NEVER, &data); };
        g.reply = answer_of(1000000);
        EXPECT_EQ(call(), 1000000);
        EXPECT_EQ(data, 0u);
        g.reply = answer_of(3, {7u, 8u, 9u});
        EXPECT_EQ(call(), 3);
        EXPECT_EQ(data, 3u);
        EXPECT_EQ(msg[KOS_ANSWER_DATA], 7u);
        EXPECT_EQ(kos_request_call(2u, msg, 0u, sizeof(msg), KOS_NEVER, nullptr), 3);
        g.reply = answer_of(-KOS_EIO, {2u, 0u, 0u, 0u});
        EXPECT_EQ(call(), -KOS_EIO);
        EXPECT_EQ(data, 4u) << "a failed result may have some";
    }

    TEST_F(Service, a_call_that_brought_no_result_has_no_data)
    {
        size_t data = 9u;
        g.call_rc = -KOS_EPIPE;
        EXPECT_EQ(kos_request_call(2u, msg, 0u, sizeof(msg), KOS_NEVER, &data), -KOS_EPIPE);
        EXPECT_EQ(data, 0u);
        g.call_rc = 0;
        for (size_t const len : {size_t{0u}, size_t{3u}})
        {
            g.reply = Bytes(len, 1u);
            data = 9u;
            EXPECT_EQ(kos_request_call(2u, msg, 0u, sizeof(msg), KOS_NEVER, &data), -KOS_EIO) << len;
            EXPECT_EQ(data, 0u);
        }
    }

    TEST_F(Service, an_answer_is_its_result_then_its_data)
    {
        msg[4] = 7u;
        EXPECT_EQ(kos_answer_put(msg, 1, 1u), 5u);
        EXPECT_EQ(Bytes(msg, msg + 5), answer_of(1, {7u}));
        EXPECT_EQ(kos_answer_put(msg, -KOS_EINVAL, 0u), 4u);
    }
}
